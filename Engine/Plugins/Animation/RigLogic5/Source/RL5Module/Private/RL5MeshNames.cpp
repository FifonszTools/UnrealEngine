// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5MeshNames.h"

#include "Algo/BinarySearch.h"
#include "Algo/Unique.h"
#include "Containers/StringView.h"
#include "DNA3Image.h"
#include "DNA3RigLODs.h"
#include "Misc/CString.h"
#include "Misc/StringBuilder.h"
#include "Utf8/Utf8Iterator.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <n2io/Filter.h>
#include <n2io/Unit.h>

namespace UE::RL5Module::Private
{
	// Id's place in Sorted, ascending by Precedes and each id once; INDEX_NONE where it is not there.
	static int32 IndexOf(TConstArrayView<n2io::PersistentId> Sorted, n2io::PersistentId Id)
	{
		const int32 At = Algo::LowerBound(Sorted, Id, [](n2io::PersistentId A, n2io::PersistentId B) { return Precedes(A, B); });
		return At < Sorted.Num() && Sorted[At] == Id ? At : INDEX_NONE;
	}

	// The bytes of a record as they are written.
	struct FRecordBytes
	{
		void Add(uint8 Byte)
		{
			Bytes.Add(Byte);
		}

		TArray<uint8> Bytes;
	};

	// FNV-1a 64 of the bytes as they are added, a byte at a time.
	struct FNamesDigest
	{
		void Add(uint8 Byte)
		{
			Value = (Value ^ Byte) * 0x00000100000001B3ull;
		}

		uint64 Value = 0xCBF29CE484222325ull;
	};

	// Values as little-endian bytes into Sink, whatever the host's order: the record and the two digests are written
	// alike.
	template <typename SinkType>
	struct TLittleEndian
	{
		void U8(uint8 Value)
		{
			Sink.Add(Value);
		}

		void U16(uint16 Value)
		{
			U8(static_cast<uint8>(Value));
			U8(static_cast<uint8>(Value >> 8));
		}

		void U32(uint32 Value)
		{
			for (int32 Shift = 0; Shift < 32; Shift += 8)
			{
				U8(static_cast<uint8>(Value >> Shift));
			}
		}

		void U64(uint64 Value)
		{
			for (int32 Shift = 0; Shift < 64; Shift += 8)
			{
				U8(static_cast<uint8>(Value >> Shift));
			}
		}

		void Id(n2io::PersistentId Value)
		{
			U64(Value.hi);
			U64(Value.lo);
		}

		void Text(const UTF8CHAR* Data, int32 Length)
		{
			for (int32 Index = 0; Index < Length; ++Index)
			{
				U8(static_cast<uint8>(Data[Index]));
			}
		}

		SinkType Sink;
	};

	// FromCooked's reads: each refuses, reading nothing, where the bytes left do not hold the value.
	class FRecordReader
	{
	public:
		explicit FRecordReader(TConstArrayView<uint8> InBytes)
			: Bytes(InBytes)
		{
		}

		int32 Left() const
		{
			return Bytes.Num() - At;
		}

		bool U8(uint8& Out)
		{
			if (Left() < 1)
			{
				return false;
			}
			Out = Bytes[At++];
			return true;
		}

		bool U16(uint16& Out)
		{
			uint64 Value = 0;
			if (!Little(2, Value))
			{
				return false;
			}
			Out = static_cast<uint16>(Value);
			return true;
		}

		bool U32(uint32& Out)
		{
			uint64 Value = 0;
			if (!Little(4, Value))
			{
				return false;
			}
			Out = static_cast<uint32>(Value);
			return true;
		}

		bool U64(uint64& Out)
		{
			return Little(8, Out);
		}

		bool Id(n2io::PersistentId& Out)
		{
			uint64 Hi = 0;
			uint64 Lo = 0;
			if (!U64(Hi) || !U64(Lo))
			{
				return false;
			}
			Out = n2io::PersistentId(static_cast<std::uint64_t>(Hi), static_cast<std::uint64_t>(Lo));
			return true;
		}

		// A number of entries of at least EntryBytes bytes each, refused where the bytes left cannot hold them all.
		bool Count(uint32 EntryBytes, uint32& Out)
		{
			return U32(Out) && static_cast<uint64>(Out) * EntryBytes <= static_cast<uint64>(Left());
		}

		TConstArrayView<uint8> Rest() const
		{
			return Bytes.RightChop(At);
		}

		// Length bytes in place.
		bool Span(int32 Length, const uint8*& Out)
		{
			if (Length < 0 || Left() < Length)
			{
				return false;
			}
			Out = Bytes.GetData() + At;
			At += Length;
			return true;
		}

	private:
		bool Little(int32 Length, uint64& Out)
		{
			if (Left() < Length)
			{
				return false;
			}
			Out = 0;
			for (int32 Index = 0; Index < Length; ++Index)
			{
				Out |= static_cast<uint64>(Bytes[At + Index]) << (8 * Index);
			}
			At += Length;
			return true;
		}

		TConstArrayView<uint8> Bytes;
		int32 At = 0;
	};

	// Whether Length bytes of Text name a curve as they are: well-formed UTF-8, which FName would read with '?' in place of
	// a sequence that is not, no NUL, which would end FName's read short of it, and not None, the one text FName reads as
	// None in any case.
	static bool IsCurveText(const uint8* Text, uint16 Length)
	{
		for (uint16 At = 0; At < Length; ++At)
		{
			if (Text[At] == 0u)
			{
				return false;
			}
		}
		if (Length == 4u && FCStringAnsi::Strnicmp(reinterpret_cast<const ANSICHAR*>(Text), "None", 4) == 0)
		{
			return false;
		}
		for (FUtf8Iterator It(FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(Text), static_cast<int32>(Length))); It; ++It)
		{
			// The replacement character is a sequence that is not well formed, unless the text spells it.
			if (*It == FUtf8Iterator::ReplacementCharacter)
			{
				const uint8* const Decoded = reinterpret_cast<const uint8*>(It.GetData());
				if (Text + Length - Decoded < 3 || Decoded[0] != 0xEFu || Decoded[1] != 0xBFu || Decoded[2] != 0xBDu)
				{
					return false;
				}
			}
		}
		return true;
	}

	// Adds each visited unit's place and index hash to a digest.
	class FUnitsDigest final : public n2io::Enumerator
	{
	public:
		FUnitsDigest(TLittleEndian<FNamesDigest>& InDigest, const dna3::Fragment& InFragment)
			: Digest(InDigest)
			, Fragment(InFragment)
		{
		}

		bool visit(n2io::Unit Unit) override
		{
			Digest.U32(Fragment.assetId());
			Digest.U32(Fragment.fragmentId());
			Digest.U32(Unit.type());
			Digest.U32(Unit.version());
			Digest.U32(Unit.id());
			Digest.U64(Unit.hash());
			return true;
		}

	private:
		TLittleEndian<FNamesDigest>& Digest;
		const dna3::Fragment& Fragment;
	};

	// The unit types of the rig's shape the names are read under, beside RigNamesUnitTypes: the LOD sets the pairs and the
	// active meshes are read from and the compositions a member's LODs are paired by.
	constexpr n2io::UnitType RigShapeUnitTypes[] = {dna3::units::descriptor, dna3::units::compositionIdTable};

	// Text's length and its UTF-8 bytes, ASCII letters folded to lower case.
	static void AddFoldedName(TLittleEndian<FNamesDigest>& Digest, FName Name, FUtf8StringBuilderBase& Text)
	{
		Text.Reset();
		if (!Name.IsNone())
		{
			Name.ToString(Text);
		}
		Digest.U32(static_cast<uint32>(Text.Len()));
		for (int32 Index = 0; Index < Text.Len(); ++Index)
		{
			const uint8 Byte = static_cast<uint8>(Text.GetData()[Index]);
			Digest.U8(Byte >= 'A' && Byte <= 'Z' ? static_cast<uint8>(Byte + ('a' - 'A')) : Byte);
		}
	}
}

TOptional<uint64> UE::RL5Module::Private::RigNamesDigestOf(const FDNA3LockedImage& Locked, n2io::PersistentId Composition, uint32 NumLODs)
{
	TLittleEndian<FNamesDigest> Digest;
	Digest.U8(FRL5MeshNames::CookedForm);
	Digest.Id(Composition);
	Digest.U32(NumLODs);
	const n2io::UnitTypeFilter NamesUnits(RigNamesUnitTypes, UE_ARRAY_COUNT(RigNamesUnitTypes));
	const n2io::UnitTypeFilter ShapeUnits(RigShapeUnitTypes, UE_ARRAY_COUNT(RigShapeUnitTypes));
	for (const dna3::Fragment* Fragment : Locked.GetDNA().fragments())
	{
		FUnitsDigest Units(Digest, *Fragment);
		if (!Fragment->enumerate(&Units, &NamesUnits) || !Fragment->enumerate(&Units, &ShapeUnits))
		{
			return TOptional<uint64>();
		}
	}
	return Digest.Sink.Value;
}

dna3::Result UE::RL5Module::Private::ValidateRigNamesHashes(const FDNA3LockedImage& Locked)
{
	const n2io::UnitTypeFilter NamesUnits(RigNamesUnitTypes, UE_ARRAY_COUNT(RigNamesUnitTypes));
	const n2io::UnitTypeFilter ShapeUnits(RigShapeUnitTypes, UE_ARRAY_COUNT(RigShapeUnitTypes));
	const dna3::Result OfNames = Locked.GetDNA().validate(dna3::ValidationTier::Hash, &NamesUnits);
	return OfNames ? Locked.GetDNA().validate(dna3::ValidationTier::Hash, &ShapeUnits) : OfNames;
}

uint64 UE::RL5Module::Private::MeshNamesDigestOf(const FRL5MeshCapture& Mesh)
{
	TLittleEndian<FNamesDigest> Digest;
	Digest.U32(static_cast<uint32>(Mesh.BoneNames.Num()));
	Digest.U32(static_cast<uint32>(Mesh.MorphTargets.Num()));
	TUtf8StringBuilder<NAME_SIZE> Text;
	for (const FName Bone : Mesh.BoneNames)
	{
		AddFoldedName(Digest, Bone, Text);
	}
	for (const FName MorphTarget : Mesh.MorphTargets)
	{
		AddFoldedName(Digest, MorphTarget, Text);
	}
	return Digest.Sink.Value;
}

uint64 UE::RL5Module::Private::RecordPayloadDigestOf(TConstArrayView<uint8> Payload)
{
	FNamesDigest Digest;
	for (const uint8 Byte : Payload)
	{
		Digest.Add(Byte);
	}
	return Digest.Value;
}

TOptional<FRL5RecordKey> UE::RL5Module::Private::RecordKeyOf(const FDNA3LockedImage& Locked, n2io::PersistentId Composition)
{
	const uint32 NumLODs = UE::DNA3Module::NumRigLODsOf(Locked.GetDNA(), Composition);
	const TOptional<uint64> RigDigest = RigNamesDigestOf(Locked, Composition, NumLODs);
	return RigDigest.IsSet() ? TOptional<FRL5RecordKey>(FRL5RecordKey{RigDigest.GetValue(), NumLODs}) : TOptional<FRL5RecordKey>();
}

FRL5RecordVerdict UE::RL5Module::Private::RecordOf(const FRL5MeshCapture& Mesh, const TOptional<FRL5RecordKey>& Key)
{
	if (!Mesh.CookedNames.IsValid())
	{
		return MakeError(ERL5RecordRefusal::NoRecord);
	}
	if (!Key.IsSet())
	{
		return MakeError(ERL5RecordRefusal::NoKey);
	}
	return FRL5MeshNames::FromCooked(*Mesh.CookedNames, Key->RigDigest, Mesh, Key->NumLODs);
}

TSharedPtr<const FRL5MeshMapping> UE::RL5Module::Private::MappingOf(const FRL5RecordVerdict& Record, const FRL5RigNames* Names, const FRL5MeshCapture& Mesh, const FRL5RigLogic& Rig, const rl5::EvaluationPlan& Plan, FRL5RigLOD FirstLOD)
{
	if (Record.HasValue())
	{
		return FRL5MeshMapping::Create(Rig, Plan, *Record.GetValue(), Mesh, FirstLOD).ToSharedPtr();
	}
	return Names != nullptr ? FRL5MeshMapping::Create(Rig, Plan, FRL5MeshNames::Resolve(*Names, Mesh), Mesh, FirstLOD).ToSharedPtr() : TSharedPtr<const FRL5MeshMapping>();
}

const TCHAR* UE::RL5Module::Private::DescribeRecordRefusal(ERL5RecordRefusal Refusal)
{
	switch (Refusal)
	{
	case ERL5RecordRefusal::NoRecord:
		return TEXT("it carries no cooked names record");
	case ERL5RecordRefusal::NoKey:
		return TEXT("the image's names are keyed by none, a fragment refusing the walk of their units");
	case ERL5RecordRefusal::Form:
		return TEXT("its cooked names record is of another form");
	case ERL5RecordRefusal::RigKey:
		return TEXT("its cooked names record is keyed to other names of the image, another composition or another number of LODs");
	case ERL5RecordRefusal::MeshKey:
		return TEXT("its cooked names record is keyed to other bone or morph target names of the mesh");
	case ERL5RecordRefusal::Malformed:
		return TEXT("its cooked names record is not one its keys and the mesh bound");
	}
	return TEXT("");
}

FRL5MeshNames FRL5MeshNames::Resolve(const FRL5RigNames& RigNames, const FRL5MeshCapture& Mesh)
{
	using namespace UE::RL5Module::Private;

	FRL5MeshNames Result;
	{
		const FRL5RigNames::FObjects& Defined = RigNames.Joints;
		Result.Defined.Joints = Defined.Ids.Num();
		for (int32 Index = 0; Index < Defined.Ids.Num(); ++Index)
		{
			const int32* Bone = Mesh.BoneIndices.Find(Defined.Names[Index]);
			if (Bone != nullptr && *Bone != INDEX_NONE)
			{
				FJoint& Joint = Result.Joints.AddDefaulted_GetRef();
				Joint.Id = Defined.Ids[Index];
				Joint.Bone = *Bone;
				Joint.bRoot = static_cast<bool>(RigNames.RootJoints[Index]);
			}
		}
	}

	{
		const TArray<FRL5RigNames::FMeshChannel>& Pairs = RigNames.MeshChannels;
		Result.Defined.Pairs = Pairs.Num();
		Result.PairMeshes.Reserve(Pairs.Num());
		for (const FRL5RigNames::FMeshChannel& Pair : Pairs)
		{
			Result.PairMeshes.Add(Pair.Mesh);
		}
		Result.PairMeshes.Sort([](n2io::PersistentId A, n2io::PersistentId B) { return Precedes(A, B); });
		Result.PairMeshes.SetNum(Algo::Unique(Result.PairMeshes));
		for (const FRL5RigNames::FMeshChannel& Pair : Pairs)
		{
			const int32* MorphTarget = Mesh.MorphTargetIndices.Find(Pair.MorphTarget);
			if (MorphTarget == nullptr || !Mesh.MorphTargets.IsValidIndex(*MorphTarget) || Mesh.MorphTargets[*MorphTarget].IsNone())
			{
				continue;
			}
			FMorphTarget& Matched = Result.MorphTargets.AddDefaulted_GetRef();
			Matched.Channel = Pair.Channel;
			Matched.Mesh = IndexOf(Result.PairMeshes, Pair.Mesh);
			Matched.MorphTarget = *MorphTarget;
		}
	}

	const auto MatchCurves = [](const FRL5RigNames::FObjects& Defined, TArray<FCurve>& Matched)
	{
		for (int32 Index = 0; Index < Defined.Ids.Num(); ++Index)
		{
			if (!Defined.Names[Index].IsNone())
			{
				Matched.Add(FCurve{Defined.Ids[Index], Defined.Names[Index]});
			}
		}
		return Defined.Ids.Num();
	};
	Result.Defined.AnimatedMaps = MatchCurves(RigNames.AnimatedMaps, Result.AnimatedMaps);
	Result.Defined.RawControls = MatchCurves(RigNames.RawControls, Result.RawControls);
	Result.Defined.MeshRegions = MatchCurves(RigNames.MeshRegions, Result.MeshRegions);

	Result.ActiveMeshes.SetNum(RigNames.ActiveMeshes.Num());
	for (int32 LOD = 0; LOD < RigNames.ActiveMeshes.Num(); ++LOD)
	{
		TBitArray<>& Active = Result.ActiveMeshes[LOD];
		Active.Init(false, Result.PairMeshes.Num());
		for (const n2io::PersistentId Id : RigNames.ActiveMeshes[LOD])
		{
			const int32 At = IndexOf(Result.PairMeshes, Id);
			if (At != INDEX_NONE)
			{
				Active[At] = true;
			}
		}
	}
	return Result;
}

TArray<uint8> FRL5MeshNames::ToCooked(uint64 RigDigest, const FRL5MeshCapture& Mesh) const
{
	using namespace UE::RL5Module::Private;

	TLittleEndian<FRecordBytes> Payload;
	for (const int32 Number : {Defined.Joints, Defined.Pairs, Defined.AnimatedMaps, Defined.RawControls, Defined.MeshRegions})
	{
		Payload.U32(static_cast<uint32>(Number));
	}
	Payload.U32(static_cast<uint32>(Joints.Num()));
	for (const FJoint& Joint : Joints)
	{
		Payload.Id(Joint.Id);
		Payload.U32(static_cast<uint32>(Joint.Bone) | (Joint.bRoot ? 0x80000000u : 0u));
	}
	Payload.U32(static_cast<uint32>(PairMeshes.Num()));
	for (const n2io::PersistentId PairMesh : PairMeshes)
	{
		Payload.Id(PairMesh);
	}
	Payload.U32(static_cast<uint32>(MorphTargets.Num()));
	for (const FMorphTarget& Matched : MorphTargets)
	{
		Payload.Id(Matched.Channel);
		Payload.U32(static_cast<uint32>(Matched.Mesh));
		Payload.U32(static_cast<uint32>(Matched.MorphTarget));
	}
	TUtf8StringBuilder<NAME_SIZE> Text;
	for (const TArray<FCurve>* Curves : {&AnimatedMaps, &RawControls, &MeshRegions})
	{
		Payload.U32(static_cast<uint32>(Curves->Num()));
		for (const FCurve& Each : *Curves)
		{
			Each.Curve.ToString(Text);
			if (Text.Len() >= NAME_SIZE)
			{
				return TArray<uint8>();
			}
			Payload.Id(Each.Id);
			Payload.U16(static_cast<uint16>(Text.Len()));
			Payload.Text(Text.GetData(), Text.Len());
		}
	}
	for (const TBitArray<>& Row : ActiveMeshes)
	{
		for (int32 First = 0; First < PairMeshes.Num(); First += 8)
		{
			uint8 Byte = 0;
			for (int32 Bit = 0; Bit < 8 && First + Bit < PairMeshes.Num(); ++Bit)
			{
				if (Row[First + Bit])
				{
					Byte = static_cast<uint8>(Byte | (1u << Bit));
				}
			}
			Payload.U8(Byte);
		}
	}
	TLittleEndian<FRecordBytes> Out;
	Out.U8(CookedForm);
	Out.U64(RigDigest);
	Out.U64(MeshNamesDigestOf(Mesh));
	Out.U32(static_cast<uint32>(ActiveMeshes.Num()));
	Out.U64(RecordPayloadDigestOf(Payload.Sink.Bytes));
	Out.Sink.Bytes.Append(Payload.Sink.Bytes);
	return MoveTemp(Out.Sink.Bytes);
}

// A parallel reader by design: it trusts nothing the bytes say until it has bounded it, and shares no code with Resolve.
FRL5RecordVerdict FRL5MeshNames::FromCooked(TConstArrayView<uint8> Bytes, uint64 RigDigest, const FRL5MeshCapture& Mesh, uint32 NumRigLODs)
{
	using namespace UE::RL5Module::Private;

	FRecordReader In(Bytes);
	uint8 Form = 0;
	uint64 ReadRigDigest = 0;
	uint64 ReadMeshDigest = 0;
	uint32 NumLODs = 0;
	if (!In.U8(Form))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	if (Form != CookedForm)
	{
		return MakeError(ERL5RecordRefusal::Form);
	}
	if (!In.U64(ReadRigDigest))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	if (ReadRigDigest != RigDigest)
	{
		return MakeError(ERL5RecordRefusal::RigKey);
	}
	if (!In.U64(ReadMeshDigest))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	if (ReadMeshDigest != MeshNamesDigestOf(Mesh))
	{
		return MakeError(ERL5RecordRefusal::MeshKey);
	}
	if (!In.U32(NumLODs))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	if (NumLODs != NumRigLODs)
	{
		return MakeError(ERL5RecordRefusal::RigKey);
	}
	// Ahead of any payload field: the bounds below cannot see a changed bit no index carries, a joint's root bit.
	uint64 ReadPayloadDigest = 0;
	if (!In.U64(ReadPayloadDigest) || ReadPayloadDigest != RecordPayloadDigestOf(In.Rest()))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	uint32 Numbers[5] = {};
	for (uint32& Number : Numbers)
	{
		if (!In.U32(Number) || Number > static_cast<uint32>(MAX_int32))
		{
			return MakeError(ERL5RecordRefusal::Malformed);
		}
	}
	const TSharedRef<FRL5MeshNames> Result = MakeShared<FRL5MeshNames>();
	Result->Defined.Joints = static_cast<int32>(Numbers[0]);
	Result->Defined.Pairs = static_cast<int32>(Numbers[1]);
	Result->Defined.AnimatedMaps = static_cast<int32>(Numbers[2]);
	Result->Defined.RawControls = static_cast<int32>(Numbers[3]);
	Result->Defined.MeshRegions = static_cast<int32>(Numbers[4]);

	// Create reads a bone's parent and reference rotation by the bone's index too.
	const int32 NumBones = FMath::Min3(Mesh.BoneNames.Num(), Mesh.BoneParents.Num(), Mesh.ReferenceRotations.Num());
	uint32 Num = 0;
	if (!In.Count(20u, Num) || Num > Numbers[0])
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	Result->Joints.Reserve(static_cast<int32>(Num));
	for (uint32 Index = 0; Index < Num; ++Index)
	{
		n2io::PersistentId Id;
		uint32 Bone = 0;
		if (!In.Id(Id) || !In.U32(Bone) || (Bone & 0x7FFFFFFFu) >= static_cast<uint32>(NumBones))
		{
			return MakeError(ERL5RecordRefusal::Malformed);
		}
		FJoint& Joint = Result->Joints.AddDefaulted_GetRef();
		Joint.Id = Id;
		Joint.Bone = static_cast<int32>(Bone & 0x7FFFFFFFu);
		Joint.bRoot = (Bone & 0x80000000u) != 0u;
	}

	// The distinct meshes of the pairs are no more than the pairs.
	if (!In.Count(16u, Num) || Num > Numbers[1])
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	Result->PairMeshes.Reserve(static_cast<int32>(Num));
	for (uint32 Index = 0; Index < Num; ++Index)
	{
		n2io::PersistentId Id;
		if (!In.Id(Id) || (Index != 0u && !Precedes(Result->PairMeshes.Last(), Id)))
		{
			return MakeError(ERL5RecordRefusal::Malformed);
		}
		Result->PairMeshes.Add(Id);
	}
	const uint32 NumPairMeshes = static_cast<uint32>(Result->PairMeshes.Num());

	if (!In.Count(24u, Num) || Num > Numbers[1])
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	Result->MorphTargets.Reserve(static_cast<int32>(Num));
	for (uint32 Index = 0; Index < Num; ++Index)
	{
		n2io::PersistentId Channel;
		uint32 PairMesh = 0;
		uint32 MorphTarget = 0;
		if (!In.Id(Channel) || !In.U32(PairMesh) || !In.U32(MorphTarget) || PairMesh >= NumPairMeshes
			|| MorphTarget >= static_cast<uint32>(Mesh.MorphTargets.Num()) || Mesh.MorphTargets[static_cast<int32>(MorphTarget)].IsNone())
		{
			return MakeError(ERL5RecordRefusal::Malformed);
		}
		FMorphTarget& Matched = Result->MorphTargets.AddDefaulted_GetRef();
		Matched.Channel = Channel;
		Matched.Mesh = static_cast<int32>(PairMesh);
		Matched.MorphTarget = static_cast<int32>(MorphTarget);
	}

	// A curve's entry is at least its id, its length and one byte of text. Judged with no Curves, a text is refused unless
	// IsCurveText; given Curves, which only a record refused nowhere is, the names are made: a refusal adds none to the pool.
	const auto ReadCurves = [](FRecordReader& Reader, uint32 NumDefined, TArray<FCurve>* Curves)
	{
		uint32 NumCurves = 0;
		if (!Reader.Count(19u, NumCurves) || NumCurves > NumDefined)
		{
			return false;
		}
		if (Curves != nullptr)
		{
			Curves->Reserve(static_cast<int32>(NumCurves));
		}
		for (uint32 Index = 0; Index < NumCurves; ++Index)
		{
			n2io::PersistentId Id;
			uint16 Length = 0;
			const uint8* Text = nullptr;
			if (!Reader.Id(Id) || !Reader.U16(Length) || Length == 0u || Length >= NAME_SIZE || !Reader.Span(Length, Text))
			{
				return false;
			}
			if (Curves == nullptr)
			{
				if (!IsCurveText(Text, Length))
				{
					return false;
				}
				continue;
			}
			Curves->Add(FCurve{Id, FName(static_cast<int32>(Length), reinterpret_cast<const UTF8CHAR*>(Text))});
		}
		return true;
	};
	const FRecordReader AtTheCurves = In;
	if (!ReadCurves(In, Numbers[2], nullptr) || !ReadCurves(In, Numbers[3], nullptr) || !ReadCurves(In, Numbers[4], nullptr))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}

	const uint32 RowBytes = (NumPairMeshes + 7u) / 8u;
	if (static_cast<uint64>(NumLODs) * RowBytes > static_cast<uint64>(In.Left()))
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	// NumLODs is the caller's NumRigLODs: a rig's number, not one the bytes chose.
	Result->ActiveMeshes.SetNum(static_cast<int32>(NumLODs));
	for (TBitArray<>& Row : Result->ActiveMeshes)
	{
		Row.Init(false, static_cast<int32>(NumPairMeshes));
		for (uint32 First = 0; First < NumPairMeshes; First += 8u)
		{
			uint8 Byte = 0;
			if (!In.U8(Byte))
			{
				return MakeError(ERL5RecordRefusal::Malformed);
			}
			for (uint32 Bit = 0; Bit < 8u; ++Bit)
			{
				if ((Byte & (1u << Bit)) == 0u)
				{
					continue;
				}
				// A bit past the last mesh: the writer leaves it clear.
				if (First + Bit >= NumPairMeshes)
				{
					return MakeError(ERL5RecordRefusal::Malformed);
				}
				Row[static_cast<int32>(First + Bit)] = true;
			}
		}
	}
	if (In.Left() != 0)
	{
		return MakeError(ERL5RecordRefusal::Malformed);
	}
	FRecordReader Again = AtTheCurves;
	ReadCurves(Again, Numbers[2], &Result->AnimatedMaps);
	ReadCurves(Again, Numbers[3], &Result->RawControls);
	ReadCurves(Again, Numbers[4], &Result->MeshRegions);
	return MakeValue(TSharedRef<const FRL5MeshNames>(Result));
}
