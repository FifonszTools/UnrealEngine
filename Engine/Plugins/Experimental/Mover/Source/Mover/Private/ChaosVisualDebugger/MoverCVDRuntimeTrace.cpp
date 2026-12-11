// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVisualDebugger/MoverCVDRuntimeTrace.h"

#if WITH_CHAOS_VISUAL_DEBUGGER

#include "MoverCVDDataWrappers.h"
#include "MoverSimulationTypes.h"
#include "MoverTypes.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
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

// Mover structs are written with the CVD traced struct format: no type's own serializer runs, object references are left out,
// and a struct only reads back when it hasn't changed since the recording. One that doesn't is left out (null).
void FMoverCVDRuntimeTrace::UnwrapSimData(const FMoverCVDSimDataWrapper& InSimDataWrapper, TSharedPtr<FMoverInputCmdContext>& OutInputCmd, TSharedPtr<FMoverSyncState>& OutSyncState, TArray<TPair<FName, TSharedPtr<FMoverDataCollection>>>& OutLocalSimDataSections)
{
	using namespace Chaos::VisualDebugger;

	// Input Cmd and its collection of custom structs
	OutInputCmd = MakeShared<FMoverInputCmdContext>();
	{
		FMemoryReader ArReader(InSimDataWrapper.InputCmdBytes, /* bIsPersistent = */ true);
		if (!ReadStruct(ArReader, *FMoverInputCmdContext::StaticStruct(), OutInputCmd.Get()))
		{
			OutInputCmd.Reset();
		}
	}
	if (OutInputCmd)
	{
		FMemoryReader ArReader(InSimDataWrapper.InputMoverDataCollectionBytes, /* bIsPersistent = */ true);
		OutInputCmd->InputCollection.SerializeDebugData(ArReader);
	}

	// Sync State and its collection of custom structs
	OutSyncState = MakeShared<FMoverSyncState>();
	{
		FMemoryReader ArReader(InSimDataWrapper.SyncStateBytes, /* bIsPersistent = */ true);
		if (!ReadStruct(ArReader, *FMoverSyncState::StaticStruct(), OutSyncState.Get()))
		{
			OutSyncState.Reset();
		}
	}
	if (OutSyncState)
	{
		FMemoryReader ArReader(InSimDataWrapper.SyncStateDataCollectionBytes, /* bIsPersistent = */ true);
		OutSyncState->SyncStateCollection.SerializeDebugData(ArReader);
	}

	// Local sim data  - one deserialized FMoverDataCollection per named section
	for (const TPair<FName, TArray<uint8>>& Section : InSimDataWrapper.LocalSimDataSections)
	{
		TSharedPtr<FMoverDataCollection> DataCollection = MakeShared<FMoverDataCollection>();
		FMemoryReader ArReader(Section.Value, /* bIsPersistent = */ true);
		DataCollection->SerializeDebugData(ArReader);
		OutLocalSimDataSections.Add(TPair<FName, TSharedPtr<FMoverDataCollection>>(Section.Key, MoveTemp(DataCollection)));
	}
}

void FMoverCVDRuntimeTrace::WrapSimData(uint32 SolverID, uint32 ParticleID, const FMoverInputCmdContext& InInputCmd, const FMoverSyncState& InSyncState, const NamedDataCollections* LocalSimDataCollections, FMoverCVDSimDataWrapper& OutSimDataWrapper)
{
	using namespace Chaos::VisualDebugger;

	OutSimDataWrapper.SolverID = SolverID;
	OutSimDataWrapper.ParticleID = ParticleID;

	// Input Cmd and its collection of custom structs
	{
		FMemoryWriter ArWriter(OutSimDataWrapper.InputCmdBytes, /* bIsPersistent = */ true);
		WriteStruct(ArWriter, *FMoverInputCmdContext::StaticStruct(), &InInputCmd);
	}
	{
		FMemoryWriter ArWriter(OutSimDataWrapper.InputMoverDataCollectionBytes, /* bIsPersistent = */ true);
		const_cast<FMoverInputCmdContext&>(InInputCmd).InputCollection.SerializeDebugData(ArWriter);
	}

	// Sync State and its collection of custom structs
	{
		FMemoryWriter ArWriter(OutSimDataWrapper.SyncStateBytes, /* bIsPersistent = */ true);
		WriteStruct(ArWriter, *FMoverSyncState::StaticStruct(), &InSyncState);
	}
	{
		FMemoryWriter ArWriter(OutSimDataWrapper.SyncStateDataCollectionBytes, /* bIsPersistent = */ true);
		const_cast<FMoverSyncState&>(InSyncState).SyncStateCollection.SerializeDebugData(ArWriter);
	}

	// Local sim data  - serialize each named collection into its own section to preserve origin in the CVD viewer
	if (LocalSimDataCollections)
	{
		for (const TPair<FName, const FMoverDataCollection*>& NamedCollection : *LocalSimDataCollections)
		{
			TPair<FName, TArray<uint8>>& Section = OutSimDataWrapper.LocalSimDataSections.AddDefaulted_GetRef();
			Section.Key = NamedCollection.Key;
			if (NamedCollection.Value)
			{
				FMemoryWriter ArWriter(Section.Value, /* bIsPersistent = */ true);
				const_cast<FMoverDataCollection*>(NamedCollection.Value)->SerializeDebugData(ArWriter);
			}
		}
	}
}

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
	FMoverCVDSimDataWrapper SimDataWrapper;
	WrapSimData(SolverID, ParticleID, *InputCmd, *SyncState, LocalSimDataCollections, SimDataWrapper);
	SimDataWrapper.MarkAsValid();

	FChaosVDScopedTLSBufferAccessor TLSDataBuffer;
	Chaos::VisualDebugger::WriteDataToBuffer(TLSDataBuffer.BufferRef, SimDataWrapper);

	FChaosVisualDebuggerTrace::TraceBinaryData(TLSDataBuffer.BufferRef, FMoverCVDSimDataWrapper::WrapperTypeName);

	// Particle extra data: structured view in the CVD particle details panel.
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
