// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "HAL/UnrealMemory.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"
#include "PhysicsReplicationEntityComponent.h"
#include "SpatialMath/Vector3.h"
#include "VerseRepMovementNetSerializer.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private
{
	/** Sends one movement state of an entity body through its Iris serializer by hand, with no replication system: quantize, write, read, dequantize. */
	class FEntityMovementWire
	{
	public:
		FEntityMovementWire()
			: Serializer(UE_NET_GET_SERIALIZER(UE::Net::FVerseRepMovementNetSerializer))
		{
			Words.SetNumZeroed(NumWords);
			/** The context allocates through a private object whose allocation functions never read it, so zeroed storage stands in for it. */
			InternalContextStandIn = FMemory::MallocZeroed(1024, 16);
		}

		~FEntityMovementWire()
		{
			FMemory::Free(InternalContextStandIn);
		}

		FEntityMovementWire(const FEntityMovementWire&) = delete;
		FEntityMovementWire& operator=(const FEntityMovementWire&) = delete;

		/** Source to source through the full form, or through the delta form against Baseline when one is given. Returns the bits on the wire; 0 on a serialization error. */
		uint32 RoundTrip(const verse::VerseRepMovement& Source, const verse::VerseRepMovement* Baseline, verse::VerseRepMovement& OutTarget)
		{
			using namespace UE::Net;

			FNetBitStreamWriter Writer;
			FNetBitStreamReader Reader;
			FMemory::Memzero(Words.GetData(), NumWords * sizeof(uint32));
			Writer.InitBytes(Words.GetData(), NumWords * sizeof(uint32));
			FNetSerializationContext Context(&Reader, &Writer);
			Context.SetInternalContext(static_cast<UE::Net::Private::FInternalNetSerializationContext*>(InternalContextStandIn));

			const SIZE_T QuantizedSize = FMath::Max<SIZE_T>(Serializer.QuantizedTypeSize, 16);
			TArray<uint8, TAlignedHeapAllocator<16>> Sent;
			TArray<uint8, TAlignedHeapAllocator<16>> Previous;
			TArray<uint8, TAlignedHeapAllocator<16>> Received;
			Sent.SetNumZeroed(QuantizedSize);
			Previous.SetNumZeroed(QuantizedSize);
			Received.SetNumZeroed(QuantizedSize);

			FNetQuantizeArgs QuantizeArgs;
			QuantizeArgs.NetSerializerConfig = Serializer.DefaultConfig;
			QuantizeArgs.Source = NetSerializerValuePointer(&Source);
			QuantizeArgs.Target = NetSerializerValuePointer(Sent.GetData());
			Serializer.Quantize(Context, QuantizeArgs);
			if (Baseline != nullptr)
			{
				QuantizeArgs.Source = NetSerializerValuePointer(Baseline);
				QuantizeArgs.Target = NetSerializerValuePointer(Previous.GetData());
				Serializer.Quantize(Context, QuantizeArgs);
				FNetSerializeDeltaArgs SerializeArgs;
				SerializeArgs.NetSerializerConfig = Serializer.DefaultConfig;
				SerializeArgs.Source = NetSerializerValuePointer(Sent.GetData());
				SerializeArgs.Prev = NetSerializerValuePointer(Previous.GetData());
				Serializer.SerializeDelta(Context, SerializeArgs);
			}
			else
			{
				FNetSerializeArgs SerializeArgs;
				SerializeArgs.NetSerializerConfig = Serializer.DefaultConfig;
				SerializeArgs.Source = NetSerializerValuePointer(Sent.GetData());
				Serializer.Serialize(Context, SerializeArgs);
			}
			Writer.CommitWrites();
			const uint32 NumBits = Writer.GetPosBits();
			Reader.InitBits(Words.GetData(), NumBits);
			if (Baseline != nullptr)
			{
				FNetDeserializeDeltaArgs DeserializeArgs;
				DeserializeArgs.NetSerializerConfig = Serializer.DefaultConfig;
				DeserializeArgs.Target = NetSerializerValuePointer(Received.GetData());
				DeserializeArgs.Prev = NetSerializerValuePointer(Previous.GetData());
				Serializer.DeserializeDelta(Context, DeserializeArgs);
			}
			else
			{
				FNetDeserializeArgs DeserializeArgs;
				DeserializeArgs.NetSerializerConfig = Serializer.DefaultConfig;
				DeserializeArgs.Target = NetSerializerValuePointer(Received.GetData());
				Serializer.Deserialize(Context, DeserializeArgs);
			}
			FNetDequantizeArgs DequantizeArgs;
			DequantizeArgs.NetSerializerConfig = Serializer.DefaultConfig;
			DequantizeArgs.Source = NetSerializerValuePointer(Received.GetData());
			DequantizeArgs.Target = NetSerializerValuePointer(&OutTarget);
			Serializer.Dequantize(Context, DequantizeArgs);
			const bool bFailed = Context.HasErrorOrOverflow() || Writer.IsOverflown() || Reader.GetPosBits() != NumBits;
			return bFailed ? 0u : NumBits;
		}

	private:
		static constexpr int32 NumWords = 1024;

		const UE::Net::FNetSerializer& Serializer;
		TArray<uint32> Words;
		void* InternalContextStandIn = nullptr;
	};

	/** The largest difference on one axis between two vectors of the movement state, in engine space. */
	inline double MaxAxisError(const FVVector3& A, const FVVector3& B)
	{
		return (VerseSpatialMath::ToFVector(A) - VerseSpatialMath::ToFVector(B)).GetAbsMax();
	}
}

/** Entity, unit level: the serializer of an entity body's replicated movement, with no worlds. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityUnitSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** A moving, rotated state on no grid point of the wire. */
	static verse::VerseRepMovement MakeState(double Offset);
	/** Checks every field of a received state against the sent one, within the wire grid. */
	void CheckRoundTrip(const TCHAR* Id, const TCHAR* What, const verse::VerseRepMovement& Sent, const verse::VerseRepMovement& Received, uint32 NumBits);

	/** The wire grid of locations and velocities is 1/128 cm, rounded to nearest. */
	static constexpr double VectorGrid = 1.0 / 128.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityUnitSpec)

verse::VerseRepMovement FNetPhysEntityUnitSpec::MakeState(double Offset)
{
	verse::VerseRepMovement State;
	State.Location = VerseSpatialMath::FromFVector(FVector(1234.5678 + Offset, -987.6543 - Offset, 321.0987 + Offset));
	State.LinearVelocity = VerseSpatialMath::FromFVector(FVector(-45.6789 + Offset, 12.3456, 0.0031));
	State.AngularVelocity = VerseSpatialMath::FromAxisFVector(FVector(1.2345, -0.0123 - Offset, 77.7777));
	State.Rotation.Quaternion = FRotator(12.345 + Offset, -123.456, 67.891).Quaternion();
	State.bSimulatedPhysicSleep = false;
	State.bRepPhysics = true;
	State.ServerFrame = 123456 + static_cast<int64>(Offset);
	State.TeleportSeq = 5;
	return State;
}

void FNetPhysEntityUnitSpec::CheckRoundTrip(const TCHAR* Id, const TCHAR* What, const verse::VerseRepMovement& Sent, const verse::VerseRepMovement& Received, uint32 NumBits)
{
	using namespace UE::NetPhysics::Tests::Private;

	const double LocationError = MaxAxisError(Sent.Location, Received.Location);
	const double VelocityError = MaxAxisError(Sent.LinearVelocity, Received.LinearVelocity);
	const double AngularVelocityError = (VerseSpatialMath::ToAxisFVector(Sent.AngularVelocity) - VerseSpatialMath::ToAxisFVector(Received.AngularVelocity)).GetAbsMax();
	const double RotationErrorDegrees = FMath::RadiansToDegrees(Sent.Rotation.Quaternion.AngularDistance(Received.Rotation.Quaternion));
	const bool bExactFields = Received.ServerFrame == Sent.ServerFrame && Received.TeleportSeq == Sent.TeleportSeq && Received.bRepPhysics == Sent.bRepPhysics && Received.bSimulatedPhysicSleep == Sent.bSimulatedPhysicSleep;
	UE_LOGF(LogNetPhysicsTests, Display, "RoundTrip Path=%ls What=%ls Bits=%u LocationError=%.6f VelocityError=%.6f AngularVelocityError=%.6f RotationErrorDegrees=%.6f ExactFields=%d",
		*GetTestFullName(), What, NumBits, LocationError, VelocityError, AngularVelocityError, RotationErrorDegrees, bExactFields ? 1 : 0);
	/** Half a grid step per axis for the vectors; a rotator of three 16 bit angles is within 360 / 65536 degrees on each, 0.02 degrees together. */
	Check(Id, NumBits > 0 && bExactFields && LocationError <= 0.5 * VectorGrid + 1.e-9 && VelocityError <= 0.5 * VectorGrid + 1.e-9 && AngularVelocityError <= 0.5 * VectorGrid + 1.e-9 && RotationErrorDegrees <= 0.02,
		FString::Printf(TEXT("%s, %u bits: location off by %.6f cm, velocity by %.6f cm/s, angular velocity by %.6f on one axis (half the 1/128 grid allowed), rotation by %.6f degrees (0.02 allowed); server frame, teleport sequence and flags unchanged: %d"), What, NumBits, LocationError, VelocityError, AngularVelocityError, RotationErrorDegrees, bExactFields ? 1 : 0));
	RecorderHash.Add(static_cast<int32>(NumBits));
}

void FNetPhysEntityUnitSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private;

	ForEachDriver([this](const FNetPhysCaseContext&)
	{
		Case(TEXT("ENT-16a The movement state of an entity body round trips within the wire grid"), [this]()
		{
			FEntityMovementWire Wire;
			const verse::VerseRepMovement Sent = MakeState(0.0);
			verse::VerseRepMovement Received;
			const uint32 NumFullBits = Wire.RoundTrip(Sent, nullptr, Received);
			CheckRoundTrip(TEXT("ENT-16a.1"), TEXT("the full form"), Sent, Received, NumFullBits);

			const verse::VerseRepMovement Baseline = MakeState(3.0);
			verse::VerseRepMovement ReceivedDelta;
			const uint32 NumDeltaBits = Wire.RoundTrip(Sent, &Baseline, ReceivedDelta);
			CheckRoundTrip(TEXT("ENT-16a.2"), TEXT("the delta form against a state 3 cm and 3 frames away"), Sent, ReceivedDelta, NumDeltaBits);

			verse::VerseRepMovement Far = MakeState(0.0);
			Far.Location = VerseSpatialMath::FromFVector(FVector(2000000.123, -1500000.456, 99999.789));
			verse::VerseRepMovement ReceivedFar;
			const uint32 NumFarBits = Wire.RoundTrip(Far, nullptr, ReceivedFar);
			CheckRoundTrip(TEXT("ENT-16a.3"), TEXT("a location 20 km from the origin"), Far, ReceivedFar, NumFarBits);
		});

		Case(TEXT("ENT-16b The teleport sequence of an entity body travels in 3 bits"), [this]()
		{
			/** Characterization: the sequence wraps at 8, so 8 teleports between two states read as none. */
			FEntityMovementWire Wire;
			verse::VerseRepMovement Sent = MakeState(0.0);
			Sent.TeleportSeq = 13;
			verse::VerseRepMovement Received;
			const uint32 NumBits = Wire.RoundTrip(Sent, nullptr, Received);
			Check(TEXT("ENT-16b.1"), NumBits > 0 && Received.TeleportSeq == 5, FString::Printf(TEXT("a teleport sequence of 13 arrives as %lld; 5 expected, the low 3 bits"), Received.TeleportSeq));
			RecorderHash.Add(static_cast<int32>(Received.TeleportSeq));
		});

		Case(TEXT("ENT-16c A sleeping state of an entity body round trips"), [this]()
		{
			FEntityMovementWire Wire;
			verse::VerseRepMovement Sent = MakeState(0.0);
			Sent.bSimulatedPhysicSleep = true;
			Sent.LinearVelocity = FVVector3{};
			Sent.AngularVelocity = FVVector3{};
			verse::VerseRepMovement Received;
			const uint32 NumBits = Wire.RoundTrip(Sent, nullptr, Received);
			CheckRoundTrip(TEXT("ENT-16c.1"), TEXT("a sleeping state at rest"), Sent, Received, NumBits);
		});
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
