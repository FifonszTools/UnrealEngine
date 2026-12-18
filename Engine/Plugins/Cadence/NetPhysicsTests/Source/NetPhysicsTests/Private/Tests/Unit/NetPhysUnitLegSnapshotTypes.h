// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Serialization/Archive.h"

#include "NetPhysUnitLegSnapshotTypes.generated.h"

/** Legacy data of a fixed, large size on the wire, for the snapshot size limit case. */
USTRUCT()
struct FNetPhysUnitLegBlob : public FNetworkPhysicsData
{
	GENERATED_BODY()

	static constexpr int32 NumBlobBytes = 256;

	uint8 Blob[NumBlobBytes] = {};

	bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
	{
		SerializeFrames(Ar);
		Ar.Serialize(Blob, NumBlobBytes);
		bOutSuccess = true;
		return true;
	}
};

template<>
struct TStructOpsTypeTraits<FNetPhysUnitLegBlob> : public TStructOpsTypeTraitsBase2<FNetPhysUnitLegBlob>
{
	enum
	{
		WithNetSerializer = true,
	};
};
