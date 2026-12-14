// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Misc/Optional.h"
#include "RL5MeshMapping.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"

#include <dna3/Types.h>
#include <n2io/PersistentId.h>

namespace UE::RL5Module::Private
{
	// By the id's two words: PersistentId declares equality alone.
	inline bool Precedes(n2io::PersistentId A, n2io::PersistentId B)
	{
		return A.hi < B.hi || (A.hi == B.hi && A.lo < B.lo);
	}

	// The key of an image's names, FNV-1a 64 over little-endian bytes: FRL5MeshNames::CookedForm, Composition and NumLODs,
	// then, for every fragment in the DNA's order, every unit of RigNamesUnitTypes and then every unit of the descriptor
	// and the composition table, each in the manifest's order: its asset id, fragment id, type, version, id and index
	// hash. It reads the manifest alone, fetching nothing; the hashes are the content's only behind the Hash tier. Unset
	// where a fragment refuses the walk. Any thread that holds Locked.
	RL5MODULE_API TOptional<uint64> RigNamesDigestOf(const FDNA3LockedImage& Locked, n2io::PersistentId Composition, uint32 NumLODs);

	// The Hash tier over the units RigNamesDigestOf reads: behind its pass their index hashes are their content's, so a
	// digest taken behind it keys the names themselves. A cook's gate alone: no run-time path asks it. Any thread that
	// holds Locked.
	RL5MODULE_API dna3::Result ValidateRigNamesHashes(const FDNA3LockedImage& Locked);

	// The key of a mesh's names, FNV-1a 64 over little-endian bytes: the numbers of bones and of morph targets, then each
	// bone's name and each morph target's name in index order, each as its length and its UTF-8 text, None empty. ASCII
	// letters are folded to lower case, as FName compares them: a process that registered another case keys the same.
	// Not GetTypeHash of an FName, which differs across processes. Any thread.
	RL5MODULE_API uint64 MeshNamesDigestOf(const FRL5MeshCapture& Mesh);

	// The digest a cooked names record carries of its payload, FNV-1a 64 of Payload's bytes in order. Any thread.
	RL5MODULE_API uint64 RecordPayloadDigestOf(TConstArrayView<uint8> Payload);
}

// Why no cooked record maps a mesh: FRL5MeshNames::FromCooked's refusals and UE::RL5Module::Private::RecordOf's.
enum class ERL5RecordRefusal : uint8
{
	// The mesh carries no record (RecordOf alone).
	NoRecord,
	// The image's names are keyed by none: a fragment refused RigNamesDigestOf's walk (RecordOf alone).
	NoKey,
	// Another FRL5MeshNames::CookedForm.
	Form,
	// Another key of the image's names: their units, the composition or the rig's number of LODs.
	RigKey,
	// Another key of the mesh's names: its bone or morph target names.
	MeshKey,
	// The keys fit and the rest is no record the mesh bounds: bytes that end short or run over, a payload its digest does
	// not match, a count past the bytes, an index past the mesh.
	Malformed,
};

// A rig's names matched to one mesh: the objects that have a bone, a morph target or a curve, by object id and in the
// order of the names they were resolved from. It holds no slot: slots follow the order of reserves, so a mapping binds
// them anew. Immutable once made.
struct FRL5MeshNames
{
	struct FJoint
	{
		n2io::PersistentId Id;
		// Into the mesh's bones.
		int32 Bone = INDEX_NONE;
		bool bRoot = false;
	};

	struct FMorphTarget
	{
		n2io::PersistentId Channel;
		// Into PairMeshes.
		int32 Mesh = INDEX_NONE;
		// Into the mesh's morph targets.
		int32 MorphTarget = INDEX_NONE;
	};

	struct FCurve
	{
		n2io::PersistentId Id;
		FName Curve;
	};

	// The objects of each type the names define, matched or not: what a mapping's summary reports beside its mapped ones.
	struct FDefined
	{
		int32 Joints = 0;
		int32 Pairs = 0;
		int32 AnimatedMaps = 0;
		int32 RawControls = 0;
		int32 MeshRegions = 0;
	};

	// The one match of a rig name to a mesh: a joint is the bone of its name; a (mesh, blend shape channel) pair is the
	// morph target "<mesh>__<channel>"; a raw control or an animated map named "<object>.<attribute>" is the curve
	// "<object>_<attribute>"; a mesh region's mask is the curve "CTRL_ML_<region>". A joint without a bone, a pair without
	// a morph target and a name of another form are left out. Any thread: it reads Mesh's capture, no USkeletalMesh.
	RL5MODULE_API static FRL5MeshNames Resolve(const FRL5RigNames& RigNames, const FRL5MeshCapture& Mesh);

	// The first byte of ToCooked's bytes, the form of the rest: stepped on any change of their shape.
	enum : uint8
	{
		CookedForm = 2
	};

	// The version of the rules a record's names are made by, in its cache key and cook dependency: stepped on any change
	// of a rule by which FRL5RigNames::Read forms a name or Resolve matches one.
	enum : uint8
	{
		CookedRules = 1
	};

	// These names as Mesh's cooked record, little-endian: CookedForm | u64 RigDigest | u64 MeshNamesDigestOf(Mesh) | u32 the
	// number of LODs | u64 RecordPayloadDigestOf(the payload, every byte behind it) | u32 Defined's five numbers in their
	// order | u32 n, n joints {u64 id hi, u64 id lo, u32 Bone with bit 31 the root bit} | u32 n, n pair meshes {u64 hi,
	// u64 lo} | u32 n, n morph targets {u64 channel hi, u64 channel lo, u32 Mesh, u32 MorphTarget} | the animated maps,
	// the raw controls, the mesh regions, each u32 n, n curves {u64 hi, u64 lo, u16 length, the curve's UTF-8 text} | one
	// row a LOD of (pair meshes + 7) / 8 bytes, pair mesh m at bit m % 8 of byte m / 8, the bits past the last mesh clear.
	// Empty where a curve's text is NAME_SIZE bytes or more.
	RL5MODULE_API TArray<uint8> ToCooked(uint64 RigDigest, const FRL5MeshCapture& Mesh) const;

	// The names Bytes hold where they are a ToCooked record under RigDigest and Mesh's key, of NumRigLODs LODs, whose every
	// index fits Mesh; else the first refusal met, in the order the record's head is read: form, rig key, mesh key,
	// number of LODs (a rig key), then Malformed, the payload's digest judged ahead of any payload field; a head that ends
	// short is Malformed. Bytes may be hostile, and this parse is where every index Create reads by unchecked is bounded:
	// each bone below Mesh's bones, each morph target below Mesh's morph targets and not a None one, each pair mesh below
	// the pair meshes, each LOD's row as long as the pair meshes. No allocation is sized by a number read before the bytes
	// left are seen to hold what it numbers. Any thread.
	RL5MODULE_API static TValueOrError<TSharedRef<const FRL5MeshNames>, ERL5RecordRefusal> FromCooked(TConstArrayView<uint8> Bytes, uint64 RigDigest, const FRL5MeshCapture& Mesh, uint32 NumRigLODs);

	TArray<FJoint> Joints;
	// The distinct meshes of every pair, a matched one or not, ascending by Precedes.
	TArray<n2io::PersistentId> PairMeshes;
	// In the pairs' order.
	TArray<FMorphTarget> MorphTargets;
	TArray<FCurve> AnimatedMaps;
	TArray<FCurve> RawControls;
	TArray<FCurve> MeshRegions;
	// One entry a LOD the names were read under; a bit a PairMeshes entry, set where that mesh is active at the LOD.
	TArray<TBitArray<>> ActiveMeshes;
	FDefined Defined;
};

// A mesh's record parsed: the names, or why none.
using FRL5RecordVerdict = TValueOrError<TSharedRef<const FRL5MeshNames>, ERL5RecordRefusal>;

// What a mesh's cooked record is keyed by under one image and composition: the rig's number of LODs and the image's
// RigNamesDigestOf under it. The cook writes a record under it and a rig reads one under it.
struct FRL5RecordKey
{
	uint64 RigDigest = 0;
	uint32 NumLODs = 0;
};

namespace UE::RL5Module::Private
{
	// The key under UE::DNA3Module::NumRigLODsOf, the rig's number of LODs, whatever a LOD limit narrows: unset where
	// RigNamesDigestOf is. Any thread that holds Locked.
	RL5MODULE_API TOptional<FRL5RecordKey> RecordKeyOf(const FDNA3LockedImage& Locked, n2io::PersistentId Composition);

	// FRL5MeshNames::FromCooked of Mesh's CookedNames under Key; NoRecord where Mesh carries none, else NoKey where Key is
	// unset. The mesh's digest is taken here: a residency asks it once a holder, on its task. Any thread.
	RL5MODULE_API FRL5RecordVerdict RecordOf(const FRL5MeshCapture& Mesh, const TOptional<FRL5RecordKey>& Key);

	// The one choice of what maps a mesh: FRL5MeshMapping::Create of Rig from Plan, whole from FirstLOD, by Record's names
	// where it holds them, else by Names (null: none) resolved on Mesh; else null, a mesh no mapping drives, for the
	// residency to judge. Any thread.
	TSharedPtr<const FRL5MeshMapping> MappingOf(const FRL5RecordVerdict& Record, const FRL5RigNames* Names, const FRL5MeshCapture& Mesh, const FRL5RigLogic& Rig, const rl5::EvaluationPlan& Plan, FRL5RigLOD FirstLOD);

	// The clause a log line states Refusal by.
	RL5MODULE_API const TCHAR* DescribeRecordRefusal(ERL5RecordRefusal Refusal);
}
