// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/ReplicatedState.h"
#include "HAL/UnrealMemory.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "NetPhysTestSpec.h"
#include "RepMovementNetSerializer.h"
#include "UObject/CoreNet.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMovement
{
	struct FMovVectorLevel
	{
		EVectorQuantization Level = EVectorQuantization::RoundWholeNumber;
		/** Steps per unit of the legacy grid, a power of ten, and of the Iris grid, a power of two. */
		double LegacyScale = 1.0;
		double IrisScale = 1.0;
	};

	struct FMovRotatorLevel
	{
		ERotatorQuantization Level = ERotatorQuantization::ByteComponents;
		double StepDegrees = 360.0 / 256.0;
	};

	static const FMovVectorLevel VectorLevels[] = {
		{ EVectorQuantization::RoundWholeNumber, 1.0, 1.0 },
		{ EVectorQuantization::RoundOneDecimal, 10.0, 8.0 },
		{ EVectorQuantization::RoundTwoDecimals, 100.0, 128.0 },
	};

	static const FMovRotatorLevel RotatorLevels[] = {
		{ ERotatorQuantization::ByteComponents, 360.0 / 256.0 },
		{ ERotatorQuantization::ShortComponents, 360.0 / 65536.0 },
	};

	/** A stamped physics update with every optional part present, on values that lie on none of the grids. */
	static FRepMovement MakeMovement(const EVectorQuantization VectorLevel, const ERotatorQuantization RotatorLevel)
	{
		FRepMovement Movement;
		Movement.Location = FVector(1234.567, -89.123, 4321.789);
		Movement.LinearVelocity = FVector(12.345, -67.891, 0.123);
		Movement.AngularVelocity = FVector(-3.217, 45.678, 9.871);
		Movement.Acceleration = FVector(100.111, -200.222, 300.333);
		Movement.Rotation = FRotator(12.34, -123.45, 67.89);
		Movement.bSimulatedPhysicSleep = true;
		Movement.bRepPhysics = true;
		Movement.bRepAcceleration = true;
		Movement.TeleportSeq = 5;
		Movement.ServerFrame = 12345;
		Movement.ServerPhysicsHandle = 7;
		Movement.LocationQuantizationLevel = VectorLevel;
		Movement.VelocityQuantizationLevel = VectorLevel;
		Movement.RotationQuantizationLevel = RotatorLevel;
		return Movement;
	}

	struct FMovWire
	{
		TArray<uint8> Bytes;
		int64 NumBits = 0;
	};

	/** Through FRepMovement::NetSerialize. The receiver has the sender's quantization levels, which this format does not carry. */
	static bool LegacyRoundTrip(const FRepMovement& Source, FRepMovement& Out, FMovWire& OutWire)
	{
		FRepMovement Sent = Source;
		FNetBitWriter Writer(0);
		bool bSaveSuccess = false;
		Sent.NetSerialize(Writer, nullptr, bSaveSuccess);
		OutWire.NumBits = Writer.GetNumBits();
		OutWire.Bytes = TArray<uint8>(Writer.GetData(), static_cast<int32>(Writer.GetNumBytes()));

		Out = FRepMovement();
		Out.LocationQuantizationLevel = Source.LocationQuantizationLevel;
		Out.VelocityQuantizationLevel = Source.VelocityQuantizationLevel;
		Out.RotationQuantizationLevel = Source.RotationQuantizationLevel;
		FNetBitReader Reader(nullptr, OutWire.Bytes.GetData(), OutWire.NumBits);
		bool bLoadSuccess = false;
		Out.NetSerialize(Reader, nullptr, bLoadSuccess);
		return bSaveSuccess && bLoadSuccess && !Writer.IsError() && !Reader.IsError() && Reader.GetBitsLeft() == 0;
	}

	/** Through the Iris serializer of FRepMovement: quantize, serialize, deserialize, dequantize. */
	static bool IrisRoundTrip(const FRepMovement& Source, FRepMovement& Out, FMovWire& OutWire)
	{
		const UE::Net::FNetSerializer& Serializer = UE_NET_GET_SERIALIZER(UE::Net::FRepMovementNetSerializer);
		void* QuantizedSource = FMemory::MallocZeroed(Serializer.QuantizedTypeSize, Serializer.QuantizedTypeAlignment);
		void* QuantizedTarget = FMemory::MallocZeroed(Serializer.QuantizedTypeSize, Serializer.QuantizedTypeAlignment);
		ON_SCOPE_EXIT
		{
			FMemory::Free(QuantizedSource);
			FMemory::Free(QuantizedTarget);
		};

		UE::Net::FNetSerializationContext QuantizeContext;
		UE::Net::FNetQuantizeArgs QuantizeArgs;
		QuantizeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		QuantizeArgs.Source = UE::Net::NetSerializerValuePointer(&Source);
		QuantizeArgs.Target = UE::Net::NetSerializerValuePointer(QuantizedSource);
		Serializer.Quantize(QuantizeContext, QuantizeArgs);

		TArray<uint32> Buffer;
		Buffer.SetNumZeroed(64);
		UE::Net::FNetBitStreamWriter Writer;
		Writer.InitBytes(Buffer.GetData(), static_cast<uint32>(Buffer.Num() * sizeof(uint32)));
		UE::Net::FNetSerializationContext WriteContext(&Writer);
		UE::Net::FNetSerializeArgs SerializeArgs;
		SerializeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		SerializeArgs.Source = UE::Net::NetSerializerValuePointer(QuantizedSource);
		Serializer.Serialize(WriteContext, SerializeArgs);
		Writer.CommitWrites();
		const uint32 NumBits = Writer.GetPosBits();
		OutWire.NumBits = NumBits;
		OutWire.Bytes = TArray<uint8>(reinterpret_cast<const uint8*>(Buffer.GetData()), static_cast<int32>((NumBits + 7) / 8));

		UE::Net::FNetBitStreamReader Reader;
		Reader.InitBits(Buffer.GetData(), NumBits);
		UE::Net::FNetSerializationContext ReadContext(&Reader);
		UE::Net::FNetDeserializeArgs DeserializeArgs;
		DeserializeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		DeserializeArgs.Target = UE::Net::NetSerializerValuePointer(QuantizedTarget);
		Serializer.Deserialize(ReadContext, DeserializeArgs);

		Out = FRepMovement();
		UE::Net::FNetSerializationContext DequantizeContext;
		UE::Net::FNetDequantizeArgs DequantizeArgs;
		DequantizeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		DequantizeArgs.Source = UE::Net::NetSerializerValuePointer(QuantizedTarget);
		DequantizeArgs.Target = UE::Net::NetSerializerValuePointer(&Out);
		Serializer.Dequantize(DequantizeContext, DequantizeArgs);
		return !WriteContext.HasErrorOrOverflow() && !ReadContext.HasErrorOrOverflow() && Reader.GetPosBits() == NumBits;
	}

	static double MaxAxisDifference(const FVector& A, const FVector& B)
	{
		return (A - B).GetAbsMax();
	}

	static double MaxAxisDifference(const FRotator& A, const FRotator& B)
	{
		const double Pitch = FMath::Abs(FRotator::NormalizeAxis(A.Pitch - B.Pitch));
		const double Yaw = FMath::Abs(FRotator::NormalizeAxis(A.Yaw - B.Yaw));
		const double Roll = FMath::Abs(FRotator::NormalizeAxis(A.Roll - B.Roll));
		return FMath::Max3(Pitch, Yaw, Roll);
	}

	/** The largest difference over the four vectors of a physics update. */
	static double MaxVectorDifference(const FRepMovement& A, const FRepMovement& B)
	{
		return FMath::Max(FMath::Max(MaxAxisDifference(A.Location, B.Location), MaxAxisDifference(A.LinearVelocity, B.LinearVelocity)), FMath::Max(MaxAxisDifference(A.AngularVelocity, B.AngularVelocity), MaxAxisDifference(A.Acceleration, B.Acceleration)));
	}

	static bool AreFlagsAndFrameEqual(const FRepMovement& A, const FRepMovement& B)
	{
		return A.bSimulatedPhysicSleep == B.bSimulatedPhysicSleep && A.bRepPhysics == B.bRepPhysics && A.bRepAcceleration == B.bRepAcceleration
			&& A.TeleportSeq == B.TeleportSeq && A.ServerFrame == B.ServerFrame && A.ServerPhysicsHandle == B.ServerPhysicsHandle;
	}

	/** Half a grid step plus what double and float arithmetic can add on values of this size. */
	static double GetGridTolerance(const double Step)
	{
		return 0.5 * Step + 1.0e-4;
	}

	/** Two decoded values count as the same when they differ by less than any grid step of any level. */
	static constexpr double SameValueTolerance = 1.0e-4;

	enum class EMovPath : uint8
	{
		Legacy,
		Iris,
	};

	static bool RoundTrip(const EMovPath Path, const FRepMovement& Source, FRepMovement& Out, FMovWire& OutWire)
	{
		return Path == EMovPath::Legacy ? LegacyRoundTrip(Source, Out, OutWire) : IrisRoundTrip(Source, Out, OutWire);
	}
}

/** Unit.Movement: the replicated movement struct through its legacy and its Iris wire format. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMovementSpec, "Unit.Movement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Round trips every combination of vector and rotator level through one path and checks flags, vector error and rotation error. */
	void CheckRoundTripPerLevel(bool bIris, const TCHAR* FlagsId, const TCHAR* VectorId, const TCHAR* RotationId);
	/** Whether both paths decode the vectors of an update at one vector level to the same values; logs the largest difference. */
	bool DecodeVectorsAlike(int32 VectorLevelIndex, const TCHAR* LogKey);
	/** Whether both paths decode the rotation of an update at one rotator level to the same values; logs the largest difference. */
	bool DecodeRotationAlike(int32 RotatorLevelIndex, const TCHAR* LogKey);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMovementSpec)

void FNetPhysUnitMovementSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMovement;

	Case(TEXT("U-MOV-01 Round trip per quantization level through the legacy NetSerialize"), [this]()
	{
		CheckRoundTripPerLevel(/*bIris*/ false, TEXT("U-MOV-01.1"), TEXT("U-MOV-01.2"), TEXT("U-MOV-01.3"));
	});

	Case(TEXT("U-MOV-01 Round trip per quantization level through the Iris serializer"), [this]()
	{
		CheckRoundTripPerLevel(/*bIris*/ true, TEXT("U-MOV-01.4"), TEXT("U-MOV-01.5"), TEXT("U-MOV-01.6"));

		/** This format carries the three quantization levels, so a receiver with other levels decodes with the sender's. */
		const FRepMovement Source = MakeMovement(EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents);
		FRepMovement Decoded;
		FMovWire Wire;
		const bool bOk = IrisRoundTrip(Source, Decoded, Wire);
		Check(TEXT("U-MOV-01.7"), bOk && Decoded.LocationQuantizationLevel == Source.LocationQuantizationLevel && Decoded.VelocityQuantizationLevel == Source.VelocityQuantizationLevel && Decoded.RotationQuantizationLevel == Source.RotationQuantizationLevel, FString::Printf(TEXT("the decoded levels are location %d, velocity %d, rotation %d, sent 2, 2, 1"), static_cast<int32>(Decoded.LocationQuantizationLevel), static_cast<int32>(Decoded.VelocityQuantizationLevel), static_cast<int32>(Decoded.RotationQuantizationLevel)));
	});

	Case(TEXT("U-MOV-01.Parity The Iris serializer and the legacy NetSerialize decode to the same values"), [this]()
	{
		int32 NumCombinationsWithOtherFlags = 0;
		for (const FMovVectorLevel& VectorLevel : VectorLevels)
		{
			for (const FMovRotatorLevel& RotatorLevel : RotatorLevels)
			{
				const FRepMovement Source = MakeMovement(VectorLevel.Level, RotatorLevel.Level);
				FRepMovement Legacy;
				FRepMovement Iris;
				FMovWire LegacyWire;
				FMovWire IrisWire;
				const bool bOk = LegacyRoundTrip(Source, Legacy, LegacyWire) && IrisRoundTrip(Source, Iris, IrisWire);
				NumCombinationsWithOtherFlags += (bOk && AreFlagsAndFrameEqual(Legacy, Iris)) ? 0 : 1;
			}
		}
		Check(TEXT("U-MOV-01.Parity.1"), NumCombinationsWithOtherFlags == 0, FString::Printf(TEXT("%d of 6 level combinations decode the flags, the teleport sequence, the server frame or the physics handle differently on the two paths"), NumCombinationsWithOtherFlags));

		const bool bWholeAlike = DecodeVectorsAlike(0, TEXT("VectorDifferenceRoundWholeNumber"));
		Check(TEXT("U-MOV-01.Parity.2"), bWholeAlike, TEXT("at RoundWholeNumber the two paths decode the location, the velocities and the acceleration to the same values"));
		const bool bOneDecimalAlike = DecodeVectorsAlike(1, TEXT("VectorDifferenceRoundOneDecimal"));
		Check(TEXT("U-MOV-01.Parity.3"), bOneDecimalAlike, TEXT("at RoundOneDecimal the two paths decode the location, the velocities and the acceleration to the same values"));
		const bool bTwoDecimalsAlike = DecodeVectorsAlike(2, TEXT("VectorDifferenceRoundTwoDecimals"));
		Check(TEXT("U-MOV-01.Parity.4"), bTwoDecimalsAlike, TEXT("at RoundTwoDecimals the two paths decode the location, the velocities and the acceleration to the same values"));
		const bool bByteAlike = DecodeRotationAlike(0, TEXT("RotationDifferenceByteComponents"));
		Check(TEXT("U-MOV-01.Parity.5"), bByteAlike, TEXT("at ByteComponents the two paths decode the rotation to the same values"));
		const bool bShortAlike = DecodeRotationAlike(1, TEXT("RotationDifferenceShortComponents"));
		Check(TEXT("U-MOV-01.Parity.6"), bShortAlike, TEXT("at ShortComponents the two paths decode the rotation to the same values"));
	});

	Case(TEXT("U-MOV-02 The teleport sequence travels in 3 bits and wraps at 8"), [this]()
	{
		/** Char.: pins today's behaviour, eight teleports between two updates give the receiver the sequence it already had (TP-13). */
		const EMovPath Paths[] = { EMovPath::Legacy, EMovPath::Iris };
		const TCHAR* SurviveIds[] = { TEXT("U-MOV-02.1"), TEXT("U-MOV-02.4") };
		const TCHAR* EightAheadIds[] = { TEXT("U-MOV-02.2"), TEXT("U-MOV-02.5") };
		const TCHAR* SevenAheadIds[] = { TEXT("U-MOV-02.3"), TEXT("U-MOV-02.6") };
		for (int32 PathIndex = 0; PathIndex < UE_ARRAY_COUNT(Paths); ++PathIndex)
		{
			int32 NumChanged = 0;
			int32 NumEightAheadSeen = 0;
			int32 NumSevenAheadMissed = 0;
			for (uint8 Sequence = 0; Sequence < 8; ++Sequence)
			{
				FRepMovement Source = MakeMovement(EVectorQuantization::RoundWholeNumber, ERotatorQuantization::ByteComponents);
				Source.TeleportSeq = Sequence;
				FRepMovement Decoded;
				FMovWire Wire;
				const bool bOk = RoundTrip(Paths[PathIndex], Source, Decoded, Wire);
				NumChanged += (bOk && Decoded.TeleportSeq == Sequence) ? 0 : 1;

				FRepMovement EightAhead = Source;
				EightAhead.TeleportSeq = static_cast<uint8>(Sequence + 8);
				FRepMovement DecodedEightAhead;
				FMovWire EightAheadWire;
				const bool bEightOk = RoundTrip(Paths[PathIndex], EightAhead, DecodedEightAhead, EightAheadWire);
				NumEightAheadSeen += (bEightOk && DecodedEightAhead.TeleportSeq == Decoded.TeleportSeq && EightAheadWire.NumBits == Wire.NumBits && EightAheadWire.Bytes == Wire.Bytes) ? 0 : 1;

				FRepMovement SevenAhead = Source;
				SevenAhead.TeleportSeq = static_cast<uint8>(Sequence + 7);
				FRepMovement DecodedSevenAhead;
				FMovWire SevenAheadWire;
				const bool bSevenOk = RoundTrip(Paths[PathIndex], SevenAhead, DecodedSevenAhead, SevenAheadWire);
				NumSevenAheadMissed += (bSevenOk && DecodedSevenAhead.TeleportSeq != Decoded.TeleportSeq) ? 0 : 1;
			}
			const TCHAR* PathName = Paths[PathIndex] == EMovPath::Legacy ? TEXT("legacy") : TEXT("Iris");
			Check(SurviveIds[PathIndex], NumChanged == 0, FString::Printf(TEXT("%s: %d of the sequences 0..7 decode to another value"), PathName, NumChanged));
			Check(EightAheadIds[PathIndex], NumEightAheadSeen == 0, FString::Printf(TEXT("%s: %d of 8 updates that are eight teleports ahead differ on the wire or after the decode from the update before the teleports, expected none"), PathName, NumEightAheadSeen));
			Check(SevenAheadIds[PathIndex], NumSevenAheadMissed == 0, FString::Printf(TEXT("%s: %d of 8 updates that are seven teleports ahead decode to the sequence before the teleports, expected none"), PathName, NumSevenAheadMissed));
		}
	});
}

void FNetPhysUnitMovementSpec::CheckRoundTripPerLevel(const bool bIris, const TCHAR* FlagsId, const TCHAR* VectorId, const TCHAR* RotationId)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMovement;

	const EMovPath RoundTripPath = bIris ? EMovPath::Iris : EMovPath::Legacy;
	int32 NumFailedFlags = 0;
	int32 NumVectorsOffGrid = 0;
	int32 NumRotationsOffGrid = 0;
	double WorstVectorErrorInSteps = 0.0;
	double WorstRotationErrorInSteps = 0.0;
	for (const FMovVectorLevel& VectorLevel : VectorLevels)
	{
		for (const FMovRotatorLevel& RotatorLevel : RotatorLevels)
		{
			const FRepMovement Source = MakeMovement(VectorLevel.Level, RotatorLevel.Level);
			FRepMovement Decoded;
			FMovWire Wire;
			const bool bOk = RoundTrip(RoundTripPath, Source, Decoded, Wire);
			NumFailedFlags += (bOk && AreFlagsAndFrameEqual(Source, Decoded)) ? 0 : 1;

			const double VectorStep = 1.0 / (bIris ? VectorLevel.IrisScale : VectorLevel.LegacyScale);
			const double VectorError = MaxVectorDifference(Source, Decoded);
			NumVectorsOffGrid += VectorError <= GetGridTolerance(VectorStep) ? 0 : 1;
			WorstVectorErrorInSteps = FMath::Max(WorstVectorErrorInSteps, VectorError / VectorStep);

			const double RotationError = MaxAxisDifference(Source.Rotation, Decoded.Rotation);
			NumRotationsOffGrid += RotationError <= GetGridTolerance(RotatorLevel.StepDegrees) ? 0 : 1;
			WorstRotationErrorInSteps = FMath::Max(WorstRotationErrorInSteps, RotationError / RotatorLevel.StepDegrees);
		}
	}
	LogValue(bIris ? TEXT("IrisWorstVectorErrorInSteps") : TEXT("LegacyWorstVectorErrorInSteps"), WorstVectorErrorInSteps);
	LogValue(bIris ? TEXT("IrisWorstRotationErrorInSteps") : TEXT("LegacyWorstRotationErrorInSteps"), WorstRotationErrorInSteps);
	const TCHAR* PathName = bIris ? TEXT("Iris") : TEXT("legacy");
	Check(FlagsId, NumFailedFlags == 0, FString::Printf(TEXT("%s: %d of 6 level combinations fail the trip or change the sleep flag, the physics flag, the acceleration flag, the teleport sequence 5, the server frame 12345 or the physics handle 7"), PathName, NumFailedFlags));
	Check(VectorId, NumVectorsOffGrid == 0, FString::Printf(TEXT("%s: %d of 6 level combinations decode a location, velocity or acceleration more than half a grid step from the sent value; the worst error is %.4f steps"), PathName, NumVectorsOffGrid, WorstVectorErrorInSteps));
	Check(RotationId, NumRotationsOffGrid == 0, FString::Printf(TEXT("%s: %d of 6 level combinations decode a rotation more than half a grid step from the sent value; the worst error is %.4f steps"), PathName, NumRotationsOffGrid, WorstRotationErrorInSteps));
}

bool FNetPhysUnitMovementSpec::DecodeVectorsAlike(const int32 VectorLevelIndex, const TCHAR* LogKey)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMovement;

	const FRepMovement Source = MakeMovement(VectorLevels[VectorLevelIndex].Level, ERotatorQuantization::ShortComponents);
	FRepMovement Legacy;
	FRepMovement Iris;
	FMovWire LegacyWire;
	FMovWire IrisWire;
	const bool bOk = LegacyRoundTrip(Source, Legacy, LegacyWire) && IrisRoundTrip(Source, Iris, IrisWire);
	const double Difference = MaxVectorDifference(Legacy, Iris);
	LogValue(LogKey, Difference);
	return bOk && Difference <= SameValueTolerance;
}

bool FNetPhysUnitMovementSpec::DecodeRotationAlike(const int32 RotatorLevelIndex, const TCHAR* LogKey)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMovement;

	const FRepMovement Source = MakeMovement(EVectorQuantization::RoundWholeNumber, RotatorLevels[RotatorLevelIndex].Level);
	FRepMovement Legacy;
	FRepMovement Iris;
	FMovWire LegacyWire;
	FMovWire IrisWire;
	const bool bOk = LegacyRoundTrip(Source, Legacy, LegacyWire) && IrisRoundTrip(Source, Iris, IrisWire);
	const double Difference = MaxAxisDifference(Legacy.Rotation, Iris.Rotation);
	LogValue(LogKey, Difference);
	return bOk && Difference <= SameValueTolerance;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
