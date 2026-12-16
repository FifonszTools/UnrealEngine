// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVisualDebugger/MoverCVDRuntimeTrace.h"

#if WITH_CHAOS_VISUAL_DEBUGGER

#include "MoverSimulationTypes.h"
#include "MoverTypes.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "MoverComponent.h"
#include "Chaos/PhysicsObjectInterface.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "ChaosVisualDebugger/ChaosVDTraceMacros.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Interfaces/IPhysicsComponent.h"
#include "Engine/World.h"

namespace UE::MoverUtils
{

CVD_DEFINE_OPTIONAL_DATA_CHANNEL(MoverNetworkedData, EChaosVDDataChannelInitializationFlags::CanChangeEnabledState)
CVD_DEFINE_OPTIONAL_DATA_CHANNEL(MoverLocalSimData, EChaosVDDataChannelInitializationFlags::CanChangeEnabledState)

void FMoverCVDRuntimeTrace::TraceMoverData(UMoverComponent* MoverComponent, const FMoverInputCmdContext* InputCmd, const FMoverSyncState* SyncState, const NamedDataCollections* LocalSimDataCollections /*= nullptr*/)
{
	if (!FChaosVisualDebuggerTrace::IsTracing())
	{
		return;
	}

	if (!CVDDC_MoverNetworkedData->IsChannelEnabled())
	{
		return;
	}

	if (!InputCmd || !SyncState)
	{
		return;
	}

	if (UWorld* World = MoverComponent->GetWorld())
	{
		int32 ParticleID = INDEX_NONE;
		if (const IPhysicsComponent* PhysicsComponent = Cast<IPhysicsComponent>(MoverComponent->GetUpdatedComponent()))
		{
			Chaos::FReadPhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetRead();
			const Chaos::FPhysicsObject* PhysicsObject = PhysicsComponent ? PhysicsComponent->GetPhysicsObjectById(0) : nullptr; // get the root physics object
			const Chaos::FGeometryParticleHandle* ParticleHandle = PhysicsObject? Interface.GetParticle(PhysicsObject) : nullptr;
			ParticleID = ParticleHandle ? ParticleHandle->UniqueIdx().Idx : INDEX_NONE;
		}

		int32 SolverID = CVD_TRACE_GET_SOLVER_ID_FROM_WORLD(World);
		const NamedDataCollections* RecordedLocalSimDataCollections = CVDDC_MoverLocalSimData->IsChannelEnabled() ? LocalSimDataCollections : nullptr;
		TraceMoverDataPrivate(SolverID, ParticleID, InputCmd, SyncState, RecordedLocalSimDataCollections);
	}
}

void FMoverCVDRuntimeTrace::TraceMoverData(uint32 SolverID, uint32 ParticleID, const FMoverInputCmdContext* InputCmd, const FMoverSyncState* SyncState, const NamedDataCollections* LocalSimDataCollections /*= nullptr*/)
{
	if (!FChaosVisualDebuggerTrace::IsTracing())
	{
		return;
	}

	if (!CVDDC_MoverNetworkedData->IsChannelEnabled())
	{
		return;
	}

	if (!InputCmd || !SyncState)
	{
		return;
	}

	const NamedDataCollections* RecordedLocalSimDataCollections = CVDDC_MoverLocalSimData->IsChannelEnabled() ? LocalSimDataCollections : nullptr;
	TraceMoverDataPrivate(SolverID, ParticleID, InputCmd, SyncState, RecordedLocalSimDataCollections);
}

void FMoverCVDRuntimeTrace::TraceMoverDataPrivate(uint32 SolverID, uint32 ParticleID, const FMoverInputCmdContext* InputCmd, const FMoverSyncState* SyncState, const NamedDataCollections* LocalSimDataCollections /*= nullptr*/)
{
	// Mover data is traced as particle extra data: a structured view in the CVD particle details panel.
	// Each category name becomes a collapsible section header in the panel.
	// MoverNetworkedData channel is guaranteed enabled by callers; LocalSimDataCollections
	// is already nullptr when the MoverLocalSimData channel is disabled.
	using namespace Chaos::VisualDebugger;

	static const FName SyncStateCategoryName(TEXT("Sync State"));
	static const FName InputCategoryName(TEXT("Input"));
	static const FName NetworkedChannelName(TEXT("MoverNetworkedData"));
	static const FName LocalSimChannelName(TEXT("MoverLocalSimData"));

	FChaosVDParticleExtraData ExtraData;

	// Sync State: fixed UPROPERTY fields (MovementMode, LayeredMoves, etc.) as the first entry,
	// then each collection item (e.g. FMoverDefaultSyncState with Location/Velocity) individually.
	// Note: SyncStateCollection appears empty in the fixed-fields entry because FMoverDataCollection::DataArray
	// is not a UPROPERTY; the actual per-item data is in the entries that follow.
	{
		FChaosVDExtraDataCategory& SyncCat = ExtraData.Categories.AddDefaulted_GetRef();
		SyncCat.CategoryName = SyncStateCategoryName;
		SyncCat.SourceChannelId = NetworkedChannelName;
		SyncCat.AddEntry(FMoverSyncState::StaticStruct(), SyncState);
		for (const TSharedPtr<FMoverDataStructBase>& Item : SyncState->SyncStateCollection.GetDataArray())
		{
			if (Item.IsValid())
			{
				if (UScriptStruct* Struct = Item->GetScriptStruct())
				{
					SyncCat.AddEntry(Struct, Item.Get());
				}
			}
		}
	}

	// Input: FMoverInputCmdContext has no meaningful fixed UPROPERTY fields beyond InputCollection
	// itself, so only the collection items (e.g. FCharacterDefaultInputs) are added as entries.
	{
		FChaosVDExtraDataCategory& InputCat = ExtraData.Categories.AddDefaulted_GetRef();
		InputCat.CategoryName = InputCategoryName;
		InputCat.SourceChannelId = NetworkedChannelName;
		for (const TSharedPtr<FMoverDataStructBase>& Item : InputCmd->InputCollection.GetDataArray())
		{
			if (Item.IsValid())
			{
				if (UScriptStruct* Struct = Item->GetScriptStruct())
				{
					InputCat.AddEntry(Struct, Item.Get());
				}
			}
		}
	}

	// Local sim data: one named category per section (names are set by the caller, e.g. "LocalSimInput").
	if (LocalSimDataCollections)
	{
		for (const TPair<FName, const FMoverDataCollection*>& NamedCollection : *LocalSimDataCollections)
		{
			if (!NamedCollection.Value)
			{
				continue;
			}

			FChaosVDExtraDataCategory& LocalCat = ExtraData.Categories.AddDefaulted_GetRef();
			LocalCat.CategoryName = NamedCollection.Key;
			LocalCat.SourceChannelId = LocalSimChannelName;

			for (const TSharedPtr<FMoverDataStructBase>& Item : NamedCollection.Value->GetDataArray())
			{
				if (Item.IsValid())
				{
					if (UScriptStruct* Struct = Item->GetScriptStruct())
					{
						LocalCat.AddEntry(Struct, Item.Get());
					}
				}
			}
		}
	}

	TraceChaosVDParticleExtraData(static_cast<int32>(SolverID), static_cast<int32>(ParticleID), ExtraData);
}

} // namespace UE::MoverUtils

#endif // WITH_CHAOS_VISUAL_DEBUGGER
