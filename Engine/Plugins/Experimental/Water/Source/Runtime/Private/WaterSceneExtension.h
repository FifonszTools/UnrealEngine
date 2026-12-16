// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneExtensions.h"
#include "WaterRenderStageRegistry.h"
#include "Containers/ArrayView.h"
#include "DynamicData/WaterDataAtlasTypes.h"
#include "DynamicData/WaterRenderData.h"

class FSceneInterface;
class FSceneView;
class FWaterFFTCache;
class FWaterFFTSlopeVarianceCache;
class FWaterInputsProxy;
class FWaterInputProxy;

/** Game-thread view data for one render frame. */
struct FWaterViewSnapshot
{
	/** Combines view families by view key within a frame. A new frame or an empty update clears the previous entries. */
	void Merge(FWaterViewSnapshot&& InSnapshot);

	uint64 FrameCounter = MAX_uint64;

	/** Each key identifies the view for the corresponding entry in ViewParams. */
	TArray<uint32> ViewKeys;

	TArray<FWaterAtlasViewParams> ViewParams;
};

/** Owns the scene's render-thread water generation and simulation state. */
class FWaterSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(WATER_API, FWaterSceneExtension);

public:
	explicit FWaterSceneExtension(FScene& InScene);
	virtual ~FWaterSceneExtension() override;

	void RegisterStage_GameThread(FWaterStageRegistrationHandle Handle, TUniquePtr<IWaterRenderStage> Stage);
	void UnregisterStage_GameThread(FWaterStageRegistrationHandle Handle);

	void UpdateStages_GameThread(const FWaterStageUpdateContext& Context);

	template <typename StageType>
	StageType* FindStage_RT() const { return static_cast<StageType*>(FindStageByType_RT(GetWaterStageTypeId<StageType>())); }

	IWaterRenderStage* FindStageByType_RT(FWaterStageTypeId TypeId) const;

	/** Returns null if the scene has no water extension. */
	static FWaterSceneExtension* Get(FSceneInterface* SceneInterface);

	/** Add or replace a component proxy. Passing null removes only this registration. */
	void SetWaterInputProxy_RenderThread(uint64 RegistrationId, TUniquePtr<FWaterInputProxy> Proxy);

	/** A zone can reuse its previous texture while an update is pending if it still owns the same index. */
	void SetZoneStaticInfos_RenderThread(const FWaterZoneStaticInfoUpdate& InUpdate);

	/** Water time advances every frame, independently of zone readiness. */
	void SetWaterTime_RenderThread(float InTime) { StaticInfo.Global.Time = InTime; }

	const FWaterStaticInfoData& GetStaticInfo_RenderThread() const { return StaticInfo; }

	/** A nonempty update replaces only matching views within the same frame. */
	void SetViewSnapshot_RenderThread(FWaterViewSnapshot&& InSnapshot) { ViewSnapshot.Merge(MoveTemp(InSnapshot)); }

	//~ Begin ISceneExtension interface
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	//~ End ISceneExtension interface

private:
	friend class FWaterInputComponentLifetimeTest;
	friend class FWaterInputPublicationTest;
	friend class FWaterGenerationContextTest;

	void RegisterStages();

	FWaterRenderStageRegistry RenderStages;

	/** The game thread borrows the stage until unregistration queues its destruction on the render thread. */
	struct FGameThreadStage
	{
		FWaterStageRegistrationHandle Handle;
		FWaterStageTypeId TypeId;
		int32 Order;
		IWaterRenderStage* Implementation;
	};

	/** Lets the game thread update stages in order without reading the render-thread registry. */
	TArray<FGameThreadStage> GameThreadStages;

	/** Registration and removal are disallowed while stage update hooks are running. */
	bool bUpdatingStages_GT = false;

	/** Last wave height sent to the render thread. */
	float LastMaxWaveHeight_GT = 0.0f;

	/** Each scene renderer keeps its own view family state. */
	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FWaterSceneExtension);

	public:
		/** Construction can run on the game thread, so access to render-thread state must wait until the render hooks. */
		FRenderer(FSceneRendererBase& InSceneRenderer, FWaterSceneExtension& InExtension)
			: ISceneExtensionRenderer(InSceneRenderer)
			, Extension(InExtension)
		{
		}

		//~ Begin ISceneExtensionRenderer interface
		virtual void PreInitViews(FRDGBuilder& GraphBuilder) override;
		virtual void PreRender(FRDGBuilder& GraphBuilder) override;
		//~ End ISceneExtensionRenderer interface

	private:
		FWaterSceneExtension& Extension;

		/** A family can use water info even when none of its views drive simulation. */
		bool bHasWaterViews = false;

		/** Owned by the render graph and borrowed between preparation and generation. */
		FWaterFFTCache* FFTCache = nullptr;

		/** Only these views drive atlas residency, culling and generation for this family. */
		TArray<const FSceneView*, TInlineAllocator<4>> WriterViews;
	};

	/** Shared by generation contexts and scoped input registrations. */
	TSharedPtr<FWaterInputsProxy> WaterInputsProxy;

	/** Keeps each component proxy registered until the component replaces or removes it. */
	TMap<uint64, FWaterInputHandle> AuthoredInputHandles;

	/** Slope statistics survive render graphs and are shared by inputs with the same spectrum. */
	TUniquePtr<FWaterFFTSlopeVarianceCache> FFTSlopeVarianceCache;

	FWaterStaticInfoData StaticInfo;

	FWaterViewSnapshot ViewSnapshot;
};
