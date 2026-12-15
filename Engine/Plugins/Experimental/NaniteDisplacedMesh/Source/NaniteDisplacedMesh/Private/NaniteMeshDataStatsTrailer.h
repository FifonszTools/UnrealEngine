// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/CoreMiscDefines.h"

#if WITH_EDITOR && WITH_EDITORONLY_DATA

#include "Templates/PimplPtr.h"

class FArchive;
namespace Nanite { struct FNaniteMeshDataStats; }

namespace UE::NaniteDisplacedMesh::Private
{
	// Version tag of the optional diagnostic byte-breakdown trailer appended to the displaced-mesh DDC value.
	// The trailer is not part of the DDC key, so CreateDerivedDataKeyHash can't catch a format change. The reader
	// checks this tag and the serialized size instead, and reads any mismatch as no breakdown, which is harmless
	// because the breakdown is only used for reporting.
	//
	// A size check alone misses size-preserving layout changes to FNaniteMeshDataStats (reordered members, or two
	// uint32s swapped for a uint64), so bump this version whenever that struct's layout changes in any way. Old
	// records then fail the version check and read back as no breakdown instead of filling the wrong fields.
	inline constexpr uint32 NaniteMeshDataStatsTrailerVersion = 1;

	// Writes the trailer: the version tag, the struct size and the raw struct bytes. A null breakdown is written as an empty one.
	void WriteMeshDataStatsTrailer(FArchive& Ar, const Nanite::FNaniteMeshDataStats* MeshDataStats);

	// Reads the trailer at the archive's position. Returns null when there is none (records written before it
	// existed end here), or when its version or size doesn't match this build's.
	TPimplPtr<Nanite::FNaniteMeshDataStats> ReadMeshDataStatsTrailer(FArchive& Ar);
}

#endif // WITH_EDITOR && WITH_EDITORONLY_DATA
