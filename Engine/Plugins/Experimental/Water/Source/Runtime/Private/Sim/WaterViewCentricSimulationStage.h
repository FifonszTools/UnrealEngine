// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreGlobals.h"
#include "CoreTypes.h"
#include "RenderingThread.h"
#include "WaterGeneration.h"
#include "Containers/Map.h"
#include "DynamicData/WaterRenderTargetPlacement.h"
#include "Misc/CoreDelegates.h"
#include "Sim/WaterFixedStepClock.h"
#include "Templates/Function.h"
#include "UObject/ObjectKey.h"

#include <type_traits>

/** Per-view lifetime and clock shared by simulations; derived state owns any number of render targets and output handles. */
struct FWaterViewSimulation
{
	/** Editor redraws can skip water updates while the render frame counter continues advancing. */
	static constexpr uint32 MaxInactiveFrames = 60;

	/** True when the writer has expired or its zone was removed or replaced. Render thread only. */
	bool IsStale(const FWaterStaticInfoData& StaticInfo) const;

	/** Update view/zone identity and return whether history must reset for a zone change or camera cut. Render thread only. */
	bool Prepare(const FSceneView& View, const FWaterStaticInfoData& StaticInfo, int32 InZoneIndex);

	/** Fixed-step accumulator; concrete stages choose their rate and catch-up limit. */
	FWaterFixedStepClock Clock;

	/** Zone index last assigned to this view; tracked independently of any target's history. */
	int32 ZoneIndex = INDEX_NONE;

	/** Actor identity prevents history surviving reuse of a zone index. */
	FObjectKey ZoneObjectKey;

	/** Last render frame containing this writer; short gaps preserve simulation history. */
	uint32 LastSeenFrame = 0;
};

/** Camera-following coverage, independent of the simulation's target count and formats. */
struct FWaterSimulationPlacementSettings
{
	/** Domain width in world units at viewer altitudes up to one metre. */
	float WorldExtent = 1600.0f;

	/** Additional extent scale per metre above the first metre of altitude. */
	float AltitudeScale = 0.33f;

	/** Forward offset as a fraction of the domain half extent. */
	float ForwardShift = 0.5f;
};

namespace WaterSimulation
{
	/** Queue reset by stage identity when disabled; the function pointer receives only the live RT stage, never a captured GT instance. */
	void ResetIfDisabled_GameThread(const FWaterStageUpdateContext& Context, bool bEnabled, FWaterStageTypeId StageType, void (*Reset)(IWaterRenderStage&));

	/** Invoke synchronously once per writer key, with INDEX_NONE for invalid keys or zones so callers can remove old state. */
	void ForEachView(const FWaterGenerationContext& Context, TFunctionRef<void(uint32, const FSceneView&, int32, double)> VisitView);

	/** Compute altitude-scaled coverage for a perspective view, biased forward and snapped to the simulation's texel spacing in double precision.
	 *  TODO: Support orthographic placement and coverage without relying on the projection origin shifted by near-plane correction. */
	FWaterRenderTargetPlacement ComputePlacement(const FSceneView& View, double WaterLevelZ, int32 ZoneIndex, uint32 Resolution, const FWaterSimulationPlacementSettings& Settings);
}

/** Shared per-view lifecycle for simulation stages. Storage, numerical integration and output publication remain stage-specific. */
template <typename StageType, typename ViewSimulationType>
class TWaterViewCentricSimulationStage : public TWaterRenderStage<StageType>
{
	static_assert(std::is_base_of_v<FWaterViewSimulation, ViewSimulationType>);

protected:
	TWaterViewCentricSimulationStage() = default;
	TWaterViewCentricSimulationStage(const TWaterViewCentricSimulationStage&) = delete;
	TWaterViewCentricSimulationStage& operator=(const TWaterViewCentricSimulationStage&) = delete;
	virtual ~TWaterViewCentricSimulationStage() override { StopTrackingInactivity(); }

	/** Release the histories and their input registrations when the stage is disabled or idle. */
	virtual void ResetSimulations()
	{
		check(IsInRenderingThread());
		StopTrackingInactivity();
		Simulations.Empty();
	}

	/** Disabled stages may never reach Prepare. Resolve the live stage on RT rather than retaining a GT pointer in the queued command. */
	void ResetIfDisabled_GameThread(const FWaterStageUpdateContext& Context, bool bEnabled)
	{
		if (bWasEnabled == bEnabled)
		{
			return;
		}

		bWasEnabled = bEnabled;
		WaterSimulation::ResetIfDisabled_GameThread(Context, bEnabled, GetWaterStageTypeId<StageType>(), [](IWaterRenderStage& Stage)
		{
			static_cast<TWaterViewCentricSimulationStage&>(static_cast<StageType&>(Stage)).ResetSimulations();
		});
	}

	/** Retain briefly inactive writers, but never retain a simulation for a removed or replaced zone. */
	void PruneSimulations(const FWaterStaticInfoData& StaticInfo)
	{
		check(IsInRenderingThread());
		for (typename TMap<uint32, ViewSimulationType>::TIterator It = Simulations.CreateIterator(); It; ++It)
		{
			if (It.Value().IsStale(StaticInfo))
			{
				It.RemoveCurrent();
			}
		}
	}

	/** Visit each valid writer key once per family. Callback receives whether zone identity or a camera cut requires history reset. */
	template <typename PrepareViewType>
	void PrepareViews(const FWaterGenerationContext& Context, PrepareViewType&& PrepareView)
	{
		WaterSimulation::ForEachView(Context, [this, &Context, &PrepareView](uint32 ViewKey, const FSceneView& View, int32 ZoneIndex, double WaterLevelZ)
		{
			if (ZoneIndex == INDEX_NONE)
			{
				Simulations.Remove(ViewKey);
				return;
			}

			ViewSimulationType& Simulation = FindOrAddSimulation(ViewKey, GFrameNumberRenderThread);
			const bool bReset = Simulation.Prepare(View, Context.GetStaticInfo(), ZoneIndex);
			PrepareView(View, Simulation, bReset, WaterLevelZ);
		});

		if (Simulations.IsEmpty())
		{
			StopTrackingInactivity();
		}
	}

	/** Track the most recent writer so an idle stage can expire without scanning the views every frame. */
	ViewSimulationType& FindOrAddSimulation(uint32 ViewKey, uint32 FrameNumber)
	{
		check(IsInRenderingThread());
		if (!EndFrameHandle.IsValid())
		{
			EndFrameHandle = FCoreDelegates::OnEndFrameRT.AddRaw(this, &TWaterViewCentricSimulationStage::EndFrame_RenderThread);
		}

		ViewSimulationType& Simulation = Simulations.FindOrAdd(ViewKey);
		Simulation.LastSeenFrame = FrameNumber;
		LastWriterFrame = FrameNumber;
		return Simulation;
	}

	/** Without any water views, Prepare stops running and cannot prune the last histories. */
	void EndFrame_RenderThread()
	{
		check(IsInRenderingThread());
		if (GFrameNumberRenderThread - LastWriterFrame > FWaterViewSimulation::MaxInactiveFrames)
		{
			ResetSimulations();
		}
	}

	/** Persistent state keyed by writer view identity; erasing an entry releases all of that simulation's resources and handles. */
	TMap<uint32, ViewSimulationType> Simulations;

private:
	void StopTrackingInactivity()
	{
		if (EndFrameHandle.IsValid())
		{
			check(IsInRenderingThread());
			FCoreDelegates::OnEndFrameRT.Remove(EndFrameHandle);
			EndFrameHandle.Reset();
		}
	}

	/** The first disabled update also clears any simulations created before the first game-thread update. */
	bool bWasEnabled = true;

	FDelegateHandle EndFrameHandle;
	uint32 LastWriterFrame = 0;
};
