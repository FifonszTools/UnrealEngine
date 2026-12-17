// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SharedRigRuntimeContext.h"

#include "CoreMinimal.h"
#include "Animation/Skeleton.h"
#include "DNAIndexMapping.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/LowLevelMemTracker.h"
#include "DNAReader.h"
#include "RigLogic.h"

FSharedRigRuntimeContext::FSharedRigRuntimeContext() = default;

FSharedRigRuntimeContext::FSharedRigRuntimeContext(TSharedPtr<IDNAReader> InDNAReader, TSharedPtr<FRigLogic> InRigLogic) :
	DNAReader{InDNAReader},
	RigLogic{InRigLogic}
{
	// FRigLogic::Create/CreateFromArchive return null on failure; callers must not construct
	// a context without a live FRigLogic (a non-null FRigLogic is always fully initialized).
	checkf(RigLogic.IsValid(), TEXT("FSharedRigRuntimeContext requires a valid FRigLogic."));
	CacheVariableJointIndices();
	if ((RigLogic->GetRBFSolverCount() != 0) || (RigLogic->GetSwingCount() != 0) || (RigLogic->GetTwistCount() != 0))
	{
		CacheInverseNeutralJointRotations();
	}
}

void FSharedRigRuntimeContext::CacheVariableJointIndices()
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	const FRigLogicConfiguration& Config = RigLogic->GetConfiguration();
	const uint32 AttrCount = static_cast<uint8>(Config.TranslationType) + static_cast<uint8>(Config.RotationType) + static_cast<uint8>(Config.ScaleType);
	const uint16 LODCount = RigLogic->GetLODCount();
	VariableJointIndicesPerLOD.Reset();
	VariableJointIndicesPerLOD.AddDefaulted(LODCount);
	TSet<uint16> DistinctVariableJointIndices;
	for (uint16 LODIndex = 0; LODIndex < LODCount; ++LODIndex)
	{
		TArrayView<const uint16> VariableAttributeIndices = RigLogic->GetJointVariableAttributeIndices(LODIndex);
		DistinctVariableJointIndices.Reset();
		DistinctVariableJointIndices.Reserve(VariableAttributeIndices.Num());
		for (const uint16 AttrIndex : VariableAttributeIndices)
		{
			const uint16 JointIndex = AttrIndex / AttrCount;
			DistinctVariableJointIndices.Add(JointIndex);
		}
		VariableJointIndicesPerLOD[LODIndex].Values = DistinctVariableJointIndices.Array();
	}
}

void FSharedRigRuntimeContext::CacheInverseNeutralJointRotations()
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	static constexpr uint32 JointAttributeCount = 10;
	TArrayView<const float> NeutralJointValues = RigLogic->GetNeutralJointValues();
	ensure(NeutralJointValues.Num() % JointAttributeCount == 0);

	const int32 JointCount = NeutralJointValues.Num() / JointAttributeCount;
	InverseNeutralJointRotations.Reset(JointCount);
	for (int32 JointIndex = 0; JointIndex < JointCount; ++JointIndex)
	{
		const int32 AttrIndex = JointIndex * JointAttributeCount;
		const tdm::fquat NeutralRotation{NeutralJointValues[AttrIndex + 3], NeutralJointValues[AttrIndex + 4], NeutralJointValues[AttrIndex + 5], NeutralJointValues[AttrIndex + 6]};
		const tdm::fquat InverseNeutralRotation = tdm::inverse(NeutralRotation);
		InverseNeutralJointRotations.Add(FQuat(InverseNeutralRotation.x, InverseNeutralRotation.y, InverseNeutralRotation.z, InverseNeutralRotation.w));
	}
}

TSharedPtr<FDNAIndexMapping> FSharedRigRuntimeContext::GetOrCreateIndexMapping(const USkeleton* Skeleton, const USkeletalMesh* SkeletalMesh) const
{
	if (Skeleton == nullptr || SkeletalMesh == nullptr || !DNAReader.IsValid())
	{
		return nullptr;
	}

	const FMeshSkeletonKey Key{SkeletalMesh, Skeleton};
	{
		UE::TReadScopeLock ReadLock(MappingLock);
		if (const TSharedPtr<FDNAIndexMapping>* Found = IndexMappings.Find(Key))
		{
			if (Found->IsValid() && (*Found)->SkeletonGuid == Skeleton->GetGuid())
			{
				return *Found;
			}
		}
	}

	UE::TWriteScopeLock WriteLock(MappingLock);
	if (const TSharedPtr<FDNAIndexMapping>* Found = IndexMappings.Find(Key))
	{
		if (Found->IsValid() && (*Found)->SkeletonGuid == Skeleton->GetGuid())
		{
			return *Found;
		}
	}

	// Prune entries for GC'd meshes / skeletons; eager snapshots live for the whole session.
	for (auto It = IndexMappings.CreateIterator(); It; ++It)
	{
		if (!It->Key.SkeletalMesh.IsValid() || !It->Key.Skeleton.IsValid())
		{
			It.RemoveCurrent();
		}
	}

	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
	TSharedPtr<FDNAIndexMapping> Mapping = MakeShared<FDNAIndexMapping>();
	Mapping->Init(DNAReader.Get(), Skeleton, SkeletalMesh);
	IndexMappings.Add(Key, Mapping);
	return Mapping;
}
