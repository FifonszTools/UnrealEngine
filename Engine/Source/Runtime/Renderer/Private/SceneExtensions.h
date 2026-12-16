// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ExtensionRegistry.h"
#include "RendererInterface.h"
#include "Tasks/Task.h"

class FScene;
class FSceneRendererBase;
class FViewInfo;
class FViewFamilyInfo;
class FRDGBuilder;
class FSceneUniformBuffer;
class FScenePreUpdateChangeSet;
class FScenePostUpdateChangeSet;
class ISceneExtensionUpdater;
class ISceneExtensionRenderer;
struct FEngineShowFlags;
class FRendererViewDataManager;
struct FLightSceneChangeSet;

/** Abstract interface for an extension to the persistent data of a scene */
class ISceneExtension
{
public:
	// default fallback static method that can be overridden in child classes to predicate the creation of the extension
	static bool ShouldCreateExtension(FScene& Scene) { return true; }

	explicit ISceneExtension(FScene& InScene) : Scene(InScene) {}
	virtual ~ISceneExtension() = default;

	/**
	 * InitExtension is called after _all_ scene extensions have been created, and an extension can therefore query for other extensions here.
	 */
	virtual void InitExtension(FScene& InScene) { };
	virtual ISceneExtensionUpdater* CreateUpdater() { return nullptr; }
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) { return nullptr; }

protected:
	FScene& Scene;
};

/** Abstract interface to receive change sets to perform updates based on scene primitive data. */
class ISceneExtensionUpdater
{
public:
	virtual ~ISceneExtensionUpdater() = default;

	virtual void Begin(FScene& InScene) {}
	virtual void End() {}

	/** After lights are added and removed. Removed lights are dropped in PreSceneUpdate, from the light scene data's deleted marks. */
	virtual void PostLightsUpdate(FRDGBuilder& GraphBuilder, const FLightSceneChangeSet& LightSceneChangeSet) {};

	// Some care and caution is needed when using the SceneUniforms passed in here.
	// These passes run outside of the context of the renderer so certain changes may not persist.
	// Additionally - particularly in the pre-scene update - only certain fields of the SceneUniforms will be populated (GPUScene notably).
	// Runs before lights and primitives are added and removed, once both have marked their deletions (MakeFilter().OnlyDeleted()).
	virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) {}

	virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) {}

	/**
	 * Called once the set of primitives rebuilding their static mesh state this update is final: the static mesh
	 * dirty marks (PendingAddStaticMeshes, PrimitivesNeedingStaticMeshUpdate) are locked.
	 * This is the point to launch work that rebuilds cached per-primitive state from that set.
	 */
	virtual void PostStaticMeshUpdate(FRDGBuilder& GraphBuilder) {}

	virtual void PostGPUSceneUpdate(FRDGBuilder& GraphBuilder) {}
};

/** Abstract interface for an extension to the scene renderer */
class ISceneExtensionRenderer
{
public:
	RENDERER_API explicit ISceneExtensionRenderer(FSceneRendererBase& InSceneRenderer);
	virtual ~ISceneExtensionRenderer() = default;

	virtual void Begin(FSceneRendererBase* InRenderer) { }
	virtual void End() {}

	/**
	 * Called before LaunchVisibilityTasks to allow scene extensions to prepare data for use during these steps.
	 * Note that because of the visibility tasks being launched as early as possible, this can happen before the end of FScene::Update, 
	 * Notably, it happens (when done early) _after_ SceneExtensionsUpdaters.PostStaticMeshUpdate and _before_ GPU-Scene update, in the callback Parameters.Callbacks.PostStaticMeshUpdate. 
	 * Thus, you can always rely on the updaters to have processed scene updates, but nothing after that sequencing point.
	 */
	virtual void PreVisibilityTasks(FRDGBuilder& GraphBuilder) {}

	/**
	 * Called before BeginInitViews to allow creating tasks work that have dependencies in InitViews.
	 */
	virtual void PreInitViews(FRDGBuilder& GraphBuilder) {}

	/**
	 * Perform any view dependent LOD calculations or similar to e.g., update instance state. 
	 * Called before UpdateSceneUniformBuffer.
	 */
	virtual void UpdateViewData(FRDGBuilder& GraphBuilder, const FRendererViewDataManager& ViewDataManager) {}

	// See the note in ISceneExtensionUpdater about the SceneUniforms.
	virtual void UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms) {}

	/** Called during InitViews once visibility tasks are running. Use PreVisibilityTasks to affect visibility. */
	virtual void PreComputeViewVisibility(FRDGBuilder& GraphBuilder) {}

	/** Called after dynamic mesh elements are gathered, before the GPU-Scene upload. Mesh pass setup may be running, so do not access the views' dynamic mesh elements. */
	virtual void PostGatherDynamicMeshElements(FRDGBuilder& GraphBuilder) {}

	/**
	 * Called at the start of actual scene rendering, after scene update and view visibility.
	 */
	virtual void PreRender(FRDGBuilder& GraphBuilder) {}

	/** Called once scene depth is written, after translucency on some paths. Scene color is not written yet under a ray-traced overlay, and hit proxy renders call it before drawing. */
	virtual void PostRenderOpaque(FRDGBuilder& GraphBuilder) {}

	/**
	 * Called after all rendering has concluded
	 */
	virtual void PostRender(FRDGBuilder& GraphBuilder) {}

protected:
	FSceneRendererBase& GetSceneRenderer() { return SceneRendererInternal;}

	/** The scene, views and view family of the scene renderer that created this renderer. Views are final once renderers are created. */
	FScene& Scene;
	TArray<FViewInfo>& Views;

	/** Null when the scene renderer has no view family (e.g. scene primitive rendering contexts). */
	FViewFamilyInfo* ViewFamily;

private:
	FSceneRendererBase& SceneRendererInternal;
};

/** Abstract interface for creating an instance of a scene extension */
using ISceneExtensionFactory = TExtensionFactory<ISceneExtension, FScene&>;

/** Static class used to store a global registry of extension types */
class FSceneExtensionRegistry : public TExtensionRegistry<ISceneExtension, FScene&>
{
public:
	static FSceneExtensionRegistry& Get()
	{
		InitRegistry();
		return *GlobalRegistry;
	}

	RENDERER_API void Register(ISceneExtensionFactory& Factory);

private:
	RENDERER_API static void InitRegistry();

	RENDERER_API static FSceneExtensionRegistry* GlobalRegistry;
};

/** A collection of scene extensions */
class FSceneExtensions : public TExtensionSet<ISceneExtension>
{
public:
	using FUpdaterList = TSparseArray<ISceneExtensionUpdater*, SceneRenderingSparseArrayAllocator>;
	using FRendererList = TSparseArray<ISceneExtensionRenderer*, SceneRenderingSparseArrayAllocator>;

	void Init(FScene& Scene);
	void CreateUpdaters(FUpdaterList& OutUpdaters);
	void CreateRenderers(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags, FRendererList& OutRenderers);
};

/** Performs updates for the given scene extensions */
class FSceneExtensionsUpdaters
{
	friend class FSceneExtensions;

public:
	FSceneExtensionsUpdaters() {}
	explicit FSceneExtensionsUpdaters(FScene& InScene) { Begin(InScene); }
	~FSceneExtensionsUpdaters() { End(); }

	void Begin(FScene& InScene);
	void End();
	bool IsUpdating() const { return Scene != nullptr; }

	template<typename TUpdater>
	TUpdater* GetUpdaterPtr()
	{
		const int32 Index = TUpdater::FExtension::GetExtensionID();
		return Updaters.IsValidIndex(Index) ? static_cast<TUpdater*>(Updaters[Index]) : nullptr;
	}
	template<typename TUpdater>
	const TUpdater* GetUpdaterPtr() const { return const_cast<FSceneExtensionsUpdaters*>(this)->GetUpdaterPtr<TUpdater>(); }
	template<typename TUpdater>
	TUpdater& GetUpdater()
	{
		auto Updater = GetUpdaterPtr<TUpdater>();
		check(Updater != nullptr);
		return *Updater;
	}
	template<typename TUpdater>
	const TUpdater& GetUpdater() const { return const_cast<FSceneExtensionsUpdaters*>(this)->GetUpdater<TUpdater>(); }


	void PostLightsUpdate(FRDGBuilder& GraphBuilder, const FLightSceneChangeSet& LightSceneChangeSet)
	{
		for (auto Updater : Updaters) { Updater->PostLightsUpdate(GraphBuilder, LightSceneChangeSet); }
	}

	void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
	{
		for (auto Updater : Updaters) { Updater->PreSceneUpdate(GraphBuilder, ChangeSet); }
	}

	void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet)
	{
		for (auto Updater : Updaters) { Updater->PostSceneUpdate(GraphBuilder, ChangeSet); }
	}

	void PostStaticMeshUpdate(FRDGBuilder& GraphBuilder)
	{
		for (auto Updater : Updaters) { Updater->PostStaticMeshUpdate(GraphBuilder); }
	}

	void PostGPUSceneUpdate(FRDGBuilder& GraphBuilder)
	{
		for (auto Updater : Updaters) { Updater->PostGPUSceneUpdate(GraphBuilder); }
	}

private:
	FScene* Scene = nullptr;
	FSceneExtensions::FUpdaterList Updaters;
};

/** Performs rendering for the given scene extensions */
class FSceneExtensionsRenderers
{
	friend class FSceneExtensions;

public:
	FSceneExtensionsRenderers() {}
	~FSceneExtensionsRenderers() { End(); }
	
	void Begin(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags, bool bInValidateCallbacks);
	void End();
	bool IsRendering() const { return SceneRenderer != nullptr; }

	template<typename TRenderer>
	TRenderer* GetRendererPtr()
	{
		const int32 Index = TRenderer::FExtension::GetExtensionID();
		return Renderers.IsValidIndex(Index) ? static_cast<TRenderer*>(Renderers[Index]) : nullptr;
	}
	template<typename TRenderer>
	const TRenderer* GetRendererPtr() const { return const_cast<FSceneExtensionsRenderers*>(this)->GetRendererPtr<TRenderer>(); }
	template<typename TRenderer>
	TRenderer& GetRenderer()
	{
		auto Renderer = GetRendererPtr<TRenderer>();
		check(Renderer != nullptr); 
		return *Renderer;
	}
	template<typename TRenderer>
	const TRenderer& GetRenderer() const { return const_cast<FSceneExtensionsRenderers*>(this)->GetRenderer<TRenderer>(); }
	
	/**
	 * Called before LaunchVisibilityTasks to allow scene extensions to prepare data for use during these steps.
	 * For details see ISceneExtensionRenderer::PreVisibilityTasks
	 */
	void PreVisibilityTasks(FRDGBuilder& GraphBuilder)
	{
		ValidateAdvanceCallbackStage(ECallbackStage::PreVisibilityTasks);
		for (auto Renderer : Renderers) { Renderer->PreVisibilityTasks(GraphBuilder); }
	}	

	/**
	 * Called before BeginInitViews to allow creating tasks work that have dependencies in InitViews.
	 */
	void PreInitViews(FRDGBuilder& GraphBuilder)
	{
		ValidateAdvanceCallbackStage(ECallbackStage::PreInitViews);
		for (auto Renderer : Renderers) { Renderer->PreInitViews(GraphBuilder); }
	}	

	void UpdateViewData(FRDGBuilder& GraphBuilder, const FRendererViewDataManager& ViewDataManager)
	{
		ValidateAdvanceCallbackStage(ECallbackStage::UpdateViewData);
		for (auto Renderer : Renderers) 
		{ 
			Renderer->UpdateViewData(GraphBuilder, ViewDataManager); 
		}
	}

	void UpdateSceneUniformBuffer(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniforms)
	{
		ValidateAdvanceCallbackStage(ECallbackStage::UpdateSceneUniformBuffer);
		for (auto Renderer : Renderers) { Renderer->UpdateSceneUniformBuffer(GraphBuilder, SceneUniforms); }
	}

	// Optional hooks, not every path calls them so they are not stage validated.
	void PreComputeViewVisibility(FRDGBuilder& GraphBuilder)
	{
		for (auto Renderer : Renderers) { Renderer->PreComputeViewVisibility(GraphBuilder); }
	}

	void PostGatherDynamicMeshElements(FRDGBuilder& GraphBuilder)
	{
		for (auto Renderer : Renderers) { Renderer->PostGatherDynamicMeshElements(GraphBuilder); }
	}

	void PostRenderOpaque(FRDGBuilder& GraphBuilder)
	{
		for (auto Renderer : Renderers) { Renderer->PostRenderOpaque(GraphBuilder); }
	}

	void PreRender(FRDGBuilder& GraphBuilder)
	{
		ValidateAdvanceCallbackStage(ECallbackStage::PreRender);
		for (auto Renderer : Renderers) { Renderer->PreRender(GraphBuilder); }
	}

	void PostRender(FRDGBuilder& GraphBuilder)
	{
		ValidateAdvanceCallbackStage(ECallbackStage::PostRender);
		for (auto Renderer : Renderers) { Renderer->PostRender(GraphBuilder); }
	}

private:

	// true if the callback order should be validated.
	bool bValidateCallbacks = false;
	// Just used to validate that the stages happen in the expected order and none are skipped.
	enum class ECallbackStage : int32
	{
		Begin,
		PreVisibilityTasks,
		PreInitViews,
		UpdateViewData,
		UpdateSceneUniformBuffer,
		PreRender,
		PostRender,
		End
	};
	ECallbackStage CurrentCallbackStage = ECallbackStage::Begin;

	void ValidateAdvanceCallbackStage(ECallbackStage InCallbackStage)
	{
		check(!bValidateCallbacks || InCallbackStage == CurrentCallbackStage);
		// Reset using the provided (called) stage as the subsequent stages might be ok.
		CurrentCallbackStage = static_cast<ECallbackStage>(static_cast<int32>(InCallbackStage) + 1);
	}

	FSceneRendererBase* SceneRenderer = nullptr;
	FSceneExtensions::FRendererList Renderers;
};

/** Helper to automatically register/unregister a factory implementation for a given ISceneExtension implementation */
template<typename TDerivedExtension>
class TSceneExtensionRegistration : public ISceneExtensionFactory
{
public:
	TSceneExtensionRegistration()
	{
		FSceneExtensionRegistry::Get().Register(*this);
	}

	virtual ~TSceneExtensionRegistration() = default;

	virtual ISceneExtension* CreateInstance(FScene& Scene) override
	{
		if (!TDerivedExtension::ShouldCreateExtension(Scene))
		{
			return nullptr;
		}
		return new TDerivedExtension(Scene);
	}
};

/** Use these macros in the class definitions of your extension. */
#define DECLARE_SCENE_EXTENSION(ModuleExport, ClassName) \
	DECLARE_EXTENSION_REGISTRATION(ModuleExport, ClassName, TSceneExtensionRegistration)

#define DECLARE_SCENE_EXTENSION_UPDATER(ClassName, SceneExtensionClassName) \
	public: \
		using FExtension = SceneExtensionClassName

#define DECLARE_SCENE_EXTENSION_RENDERER(ClassName, SceneExtensionClassName) \
	public: \
		using FExtension = SceneExtensionClassName

/** Use this macro in the implementation source file of your extension. */
#define IMPLEMENT_SCENE_EXTENSION(ClassName) \
	IMPLEMENT_EXTENSION_REGISTRATION(ClassName, TSceneExtensionRegistration)
