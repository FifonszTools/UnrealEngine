// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "DNA3Asset.h"
#include "DNA3Image.h"
#include "RL5AnimInstance.h"
#include "RL5AnimNodeFixture.h"
#include "RL5AuthoredRig.h"
#include "RL5Configuration.h"
#include "RL5KeptAlive.h"
#include "RL5MeshMapping.h"
#include "RL5RigInstance.h"
#include "RL5RigLogic.h"
#include "RL5SharedRig.h"
#include "RL5StoredAsset.h"

#include "CoreMinimal.h"
#include "Animation/AnimCurveTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Engine.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>
#include <dna3algo/Validation.h>
#include <n2io/PersistentId.h>
#include <pma/ScopedPtr.h>
#include <riglogic5/riglogic/RigLogic.h>
#include <riglogic5/types/AddressSpace.h>

#include <type_traits>

// A mesh LOD and a rig LOD are two types, and neither converts to the other.
static_assert(!std::is_convertible_v<FRL5MeshLOD, FRL5RigLOD> && !std::is_convertible_v<FRL5RigLOD, FRL5MeshLOD>, "a mesh LOD and a rig LOD do not convert to each other");

namespace UE::RL5Module::LODSpanTests
{
	using namespace UE::RL5Module::Tests;

	// The weight of Channel on one lane of Rig at LOD with every raw control at 1; negative where Rig refuses
	// the LOD or holds no such channel.
	static float WeightAt(const FRL5RigLogic& Rig, uint32 LOD, n2io::PersistentId Channel)
	{
		const TUniquePtr<FRL5RigInstance> Instance = FRL5RigInstance::Create(Rig, 1);
		const pma::ScopedPtr<rl5::Binding> Binding = pma::makeScoped<rl5::Binding>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
		if (!Instance.IsValid() || !Instance->GetLibraryInstance().setLOD(0u, LOD)
			|| !Rig.GetLibraryRig().bind(Binding.get(), rl5::AddressSpace::BlendShapeWeight, rl5::ConstArrayView<n2io::PersistentId>(&Channel, 1)) || Binding->slots().size() != 1)
		{
			return -1.0f;
		}
		for (const n2io::PersistentId Control : Rig.GetLibraryRig().controls(rl5::ControlType::Raw))
		{
			Instance->GetLibraryInstance().setControl(0u, Control, 1.0f);
		}
		Rig.Evaluate(*Instance);
		return static_cast<const FRL5RigInstance&>(*Instance).GetValues(rl5::AddressSpace::BlendShapeWeight)[static_cast<int32>(rl5::address(Binding->slots()[0], 0, Instance->GetLibraryInstance().laneStride()))];
	}
}

// A fragment declaring no LOD beside one declaring two, of one asset: its objects are at its chunk 0, which states
// the set of no LOD, so the semantic gate passes it (a populated chunk past the sets stated is LODChunkBeyondDeclared).
// The rig has the two LODs. A chunk stating no LOD is reserved like any and compiled by no module (RigLogic.h,
// `reserve`): the undeclared fragment's channel is an object of the rig, as of the library's own, and no LOD
// evaluates it. No mesh of it is active at any LOD: the active meshes are, mesh for mesh, those the library's own
// rig evaluates.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingAFragmentDeclaringNoLODCountHasNoActiveMesh,
	"RigLogic5.RL5.MeshMapping.AFragmentDeclaringNoLODCountHasNoActiveMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingAFragmentDeclaringNoLODCountHasNoActiveMesh::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::LODSpanTests;

	FAuthoredRig Declaring;
	FAuthoredRig Undeclared;
	TSharedPtr<FDNA3Image> Image;
	{
		auto DNA = pma::makeScoped<dna3::DNA>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
		auto UndeclaredFragment = AuthorRigFragment(Undeclared, 1u, 1u, 0u, 0u, TEXT("none_"));
		{
			auto Spans = UndeclaredFragment->descriptor().lodSpans();
			verify(Spans.resize(1u, n2io::Propagation::Off));
			Spans[0] = dna3::kNoLOD;
		}
		if (!TestTrue(TEXT("the authored fragments attach"),
			DNA->attach(AuthorRigFragment(Declaring, 1u, 0u, 2u, 0u, TEXT(""))) && DNA->attach(MoveTemp(UndeclaredFragment))))
		{
			return false;
		}
		Image = ToImage(*this, *DNA);
	}
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedImage = Image.IsValid() ? Image->TryLock() : FDNA3ImageLock<UE::DNA3Module::FFixedResidency>();
	const TSharedPtr<FRL5RigLogic> Rig = Image.IsValid() ? ValueOrNull(FRL5RigLogic::Create(LockedImage, FRL5Configuration())) : nullptr;
	if (!TestTrue(TEXT("the image compiles"), Rig.IsValid()))
	{
		return false;
	}
	const pma::ScopedPtr<rl5::RigLogic> LibraryRig = CreateLibraryRig(LockedImage, n2io::PersistentId(), *Rig);
	if (!TestTrue(TEXT("the library's own rig is created, with the LODs the one fragment declares"), LibraryRig && LibraryRig->lods().length() == 2u && Rig->GetLibraryRig().lods().length() == 2u))
	{
		return false;
	}
	TestEqual(TEXT("at LOD 0 the declaring fragment's channel follows its control"), WeightAt(*Rig, 0u, Declaring.ChannelIds[0]), 1.0f);
	const pma::ScopedPtr<rl5::Binding> OfTheLibrary = pma::makeScoped<rl5::Binding>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	TestTrue(TEXT("the undeclared fragment's channel, of a chunk stating no LOD, binds to a slot of the rig as of the library's own"),
		static_cast<bool>(LibraryRig->bind(OfTheLibrary.get(), rl5::AddressSpace::BlendShapeWeight, rl5::ConstArrayView<n2io::PersistentId>(&Undeclared.ChannelIds[0], 1)))
		&& WeightAt(*Rig, 0u, Undeclared.ChannelIds[0]) >= 0.0f);
	for (uint32 LOD = 0; LOD < 2u; ++LOD)
	{
		TestEqual(*FString::Printf(TEXT("at LOD %u no module computes the undeclared fragment's channel: its control at 1, its weight stays 0"), LOD),
			WeightAt(*Rig, LOD, Undeclared.ChannelIds[0]), 0.0f);
	}

	const FRL5RigNames Names = FRL5RigNames::Read(LockedImage, 2u, n2io::PersistentId());
	TestTrue(TEXT("the active meshes are, at every LOD of the rig and mesh for mesh, those the library's own rig evaluates there"),
		Names.ActiveMeshes == EvaluatedMeshes(*LibraryRig, LockedImage->GetDNA()));
	TestTrue(TEXT("the declaring fragment's mesh at LOD 0 and none of the undeclared fragment at any LOD"),
		Names.ActiveMeshes.Num() == 2 && Names.ActiveMeshes[0] == TArray<n2io::PersistentId>({Declaring.MeshId}) && Names.ActiveMeshes[1].IsEmpty());
	return true;
}

#endif
