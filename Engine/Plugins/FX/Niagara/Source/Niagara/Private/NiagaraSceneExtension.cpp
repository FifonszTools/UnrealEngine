// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraSceneExtension.h"

#include "DistanceField/DistanceFieldSceneExtension.h"
#include "Engine/World.h"
#include "FXSystem.h"
#include "GPUSortManagerSceneExtension.h"
#include "NiagaraGpuComputeDispatch.h"
#include "NiagaraModule.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "ShowFlags/EditorShowFlags.h"

IMPLEMENT_SCENE_EXTENSION(FNiagaraSceneExtension);

namespace UE::Niagara::SceneExtension::Private
{
	/** Placeholder in the FX system set so lookups through the FX system and pending kill keep working. Remove with the FX system interface path. */
	class FFXSystemStub : public FFXSystemInterface
	{
	public:
		static inline const FName StubName = FName(TEXT("NiagaraSceneExtensionFXSystemStub"));

		virtual FFXSystemInterface* GetInterface(const FName& InName) override
		{
			if (InName == StubName)
			{
				return this;
			}
			return InName == FNiagaraGpuComputeDispatch::Name ? FindDispatcher() : nullptr;
		}

		virtual void OnMarkPendingKill() override
		{
			if (FSceneInterface* OwnerScene = GetSceneInterface())
			{
				FNiagaraSceneExtension::DetachFromWorld_GameThread(*OwnerScene);
			}
			FFXSystemInterface::OnMarkPendingKill();
		}

		virtual void Tick(UWorld* World, float DeltaSeconds) override
		{
			if (FNiagaraGpuComputeDispatch* Dispatcher = FindDispatcher())
			{
				Dispatcher->Tick(World, DeltaSeconds);
			}
		}
#if WITH_EDITOR
		virtual void Suspend() override {}
		virtual void Resume() override {}
#endif
		virtual void DrawDebug(FCanvas* Canvas) override {}

		virtual bool ShouldDebugDraw_RenderThread() const override
		{
			const FNiagaraGpuComputeDispatch* Dispatcher = FindDispatcher();
			return Dispatcher && Dispatcher->ShouldDebugDraw_RenderThread();
		}

		virtual void DrawDebug_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, const struct FScreenPassRenderTarget& Output) override
		{
			if (FNiagaraGpuComputeDispatch* Dispatcher = FindDispatcher())
			{
				Dispatcher->DrawDebug_RenderThread(GraphBuilder, View, Output);
			}
		}

		virtual void DrawSceneDebug_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef SceneColor, FRDGTextureRef SceneDepth) override
		{
			if (FNiagaraGpuComputeDispatch* Dispatcher = FindDispatcher())
			{
				Dispatcher->DrawSceneDebug_RenderThread(GraphBuilder, View, SceneColor, SceneDepth);
			}
		}

		virtual void AddVectorField(UVectorFieldComponent* VectorFieldComponent) override {}
		virtual void RemoveVectorField(UVectorFieldComponent* VectorFieldComponent) override {}
		virtual void UpdateVectorField(UVectorFieldComponent* VectorFieldComponent) override {}
		virtual void PreInitViews(FRDGBuilder& GraphBuilder, bool bAllowGPUParticleUpdate, const TArrayView<const FSceneViewFamily*>& ViewFamilies, const FSceneViewFamily* CurrentFamily) override {}
		virtual void PostInitViews(FRDGBuilder& GraphBuilder, TConstStridedView<FSceneView> Views, bool bAllowGPUParticleUpdate) override {}
		virtual bool UsesGlobalDistanceField() const override { return false; }
		virtual bool UsesDepthBuffer() const override { return false; }
		virtual bool RequiresEarlyViewUniformBuffer() const override { return false; }
		virtual bool RequiresRayTracingScene() const override { return false; }
		virtual void PreRender(FRDGBuilder& GraphBuilder, TConstStridedView<FSceneView> Views, FSceneUniformBuffer& SceneUniformBuffer, bool bAllowGPUParticleUpdate) override {}
		virtual void PostRenderOpaque(FRDGBuilder& GraphBuilder, TConstStridedView<FSceneView> Views, FSceneUniformBuffer& SceneUniformBuffer, bool bAllowGPUParticleUpdate) override {}
		virtual FGPUSortManager* GetGPUSortManager() const override { return nullptr; }

	private:
		FNiagaraGpuComputeDispatch* FindDispatcher() const
		{
			FSceneInterface* OwnerScene = GetSceneInterface();
			return OwnerScene ? FNiagaraSceneExtension::FindDispatcher(*OwnerScene) : nullptr;
		}
	};

	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FNiagaraSceneExtension);

	public:
		FRenderer(FSceneRendererBase& InSceneRenderer, FNiagaraGpuComputeDispatch& InDispatcher)
			: ISceneExtensionRenderer(InSceneRenderer)
			, Dispatcher(InDispatcher)
		{
			if (Dispatcher.RequiresEarlyViewUniformBuffer())
			{
				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				InSceneRenderer.OnEarlyViewUniformBufferCreated.AddRaw(this, &FRenderer::OnEarlyViewUniformBufferCreated);
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}
		}

		virtual void Begin(FSceneRendererBase* InRenderer) override
		{
			FDistanceFieldSceneRenderer* DistanceFieldRenderer = Dispatcher.UsesGlobalDistanceField() ? InRenderer->GetSceneExtensionsRenderers().GetRendererPtr<FDistanceFieldSceneRenderer>() : nullptr;
			if (DistanceFieldRenderer)
			{
				DistanceFieldRenderer->RequestGlobalDistanceField();
			}
		}

		// Not PreInitViews: this must follow the BeginInitViews compute work and the hair strands guide interpolation, like FFXSystemInterface::PreInitViews.
		virtual void PreComputeViewVisibility(FRDGBuilder& GraphBuilder) override
		{
			FSceneRenderer& SceneRenderer = GetFullSceneRenderer();
			if (!SceneRenderer.Views.IsValidIndex(0))
			{
				return;
			}

			TArray<const FSceneViewFamily*, TInlineAllocator<2>> AllLinkedFamilies;
			SceneRenderer.EnumerateLinkedViewFamilies([&AllLinkedFamilies](const FSceneViewFamily& Family)
			{
				AllLinkedFamilies.Emplace(&Family);
				return true;
			});
			Dispatcher.PreInitViews(GraphBuilder, SceneRenderer.Views[0].AllowGPUParticleUpdate() && !IsHitProxyRenderer(), AllLinkedFamilies, &SceneRenderer.ViewFamily);
		}

		virtual void PostGatherDynamicMeshElements(FRDGBuilder& GraphBuilder) override
		{
			FSceneRenderer& SceneRenderer = GetFullSceneRenderer();
			if (SceneRenderer.Views.Num() > 0)
			{
				// Linked view families share the simulation, only the head link advances it. Mobile has always advanced it.
				const bool bIsMobile = GetFeatureLevelShadingPath(SceneRenderer.FeatureLevel) == EShadingPath::Mobile;
				const bool bAllowGPUSimulationUpdate = !IsHitProxyRenderer() && (bIsMobile || SceneRenderer.IsHeadLink());
				Dispatcher.PreRender(GraphBuilder, SceneRenderer.GetSceneViews(), SceneRenderer.GetSceneUniforms(), bAllowGPUSimulationUpdate);
			}
		}

		virtual void PostRenderOpaque(FRDGBuilder& GraphBuilder) override
		{
			FSceneRenderer& SceneRenderer = GetFullSceneRenderer();
			if (SceneRenderer.Views.Num() > 0)
			{
				Dispatcher.PostRenderOpaque(GraphBuilder, SceneRenderer.GetSceneViews(), SceneRenderer.GetSceneUniforms(), !IsHitProxyRenderer());
			}
		}

	private:
		// These hooks are only called by FSceneRenderer paths.
		FSceneRenderer& GetFullSceneRenderer() { return static_cast<FSceneRenderer&>(GetSceneRenderer()); }

		bool IsHitProxyRenderer() { return GetFullSceneRenderer().ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies; }

		void OnEarlyViewUniformBufferCreated(FRDGBuilder& GraphBuilder)
		{
			Dispatcher.PostInitViews(GraphBuilder, GetFullSceneRenderer().GetSceneViews(), !IsHitProxyRenderer());
		}

		FNiagaraGpuComputeDispatch& Dispatcher;
	};
}

FFXSystemInterface* UE::Niagara::SceneExtension::CreateFXSystemStub()
{
	return new Private::FFXSystemStub();
}

bool FNiagaraSceneExtension::ShouldCreateExtension(FScene& InScene)
{
	// Follow the FX system set's decision so a scene never has both a stub-less extension and a real dispatcher.
	FFXSystemInterface* FXSystem = InScene.GetFXSystem();
	return FXSystem && FXSystem->GetInterface(UE::Niagara::SceneExtension::Private::FFXSystemStub::StubName) != nullptr;
}

FNiagaraSceneExtension::FNiagaraSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
{
}

FNiagaraSceneExtension::~FNiagaraSceneExtension() = default;

void FNiagaraSceneExtension::InitExtension(FScene& InScene)
{
	FNiagaraGpuComputeDispatch* NewDispatcher = new FNiagaraGpuComputeDispatch(InScene.GetFeatureLevel(), InScene.GetShaderPlatform(), InScene.GetExtension<FGPUSortManagerSceneExtension>().GetManager());
	NewDispatcher->SetSceneInterface(&InScene);
	NewDispatcher->SetScene(&InScene);
	NewDispatcher->MarkOwnedBySceneExtension();
	DispatcherOwner = MakeShareable(NewDispatcher, [](FNiagaraGpuComputeDispatch* DispatcherToDelete)
	{
		ENQUEUE_RENDER_COMMAND(NiagaraSceneExtensionDeleteDispatcher)([DispatcherToDelete](FRHICommandListImmediate&)
		{
			delete DispatcherToDelete;
		});
	});
	Dispatcher = NewDispatcher;
}

ISceneExtensionRenderer* FNiagaraSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	check(IsInRenderingThread());
	if (Dispatcher == nullptr || bRenderDetached)
	{
		return nullptr;
	}
	return new UE::Niagara::SceneExtension::Private::FRenderer(InSceneRenderer, *Dispatcher);
}

FNiagaraGpuComputeDispatch* FNiagaraSceneExtension::FindDispatcher(FSceneInterface& InScene)
{
	FScene* RenderScene = InScene.GetRenderScene();
	FNiagaraSceneExtension* Extension = RenderScene ? RenderScene->GetExtensionPtr<FNiagaraSceneExtension>() : nullptr;
	if (Extension == nullptr)
	{
		return nullptr;
	}
	// Rendering reads the flag set in queue order, so frames queued before the detach still find the dispatcher.
	const bool bIsDetached = IsInParallelRenderingThread() ? Extension->bRenderDetached : Extension->bDetached.load(std::memory_order_acquire);
	return bIsDetached ? nullptr : Extension->Dispatcher;
}

void FNiagaraSceneExtension::DetachFromWorld_GameThread(FSceneInterface& InScene)
{
	FScene* RenderScene = InScene.GetRenderScene();
	if (FNiagaraSceneExtension* Extension = RenderScene ? RenderScene->GetExtensionPtr<FNiagaraSceneExtension>() : nullptr)
	{
		Extension->Detach_GameThread();
	}
}

void FNiagaraSceneExtension::Detach_GameThread()
{
	check(IsInGameThread());
	if (Dispatcher == nullptr || bDetached.load(std::memory_order_relaxed))
	{
		return;
	}
	// Mark pending kill before setting either flag: world managers find their dispatcher through the lookup, and render commands run inline without a render thread.
	FFXSystemInterface::MarkPendingKill(Dispatcher);
	ENQUEUE_RENDER_COMMAND(FNiagaraSceneExtensionDetach)([this](FRHICommandListImmediate&) { bRenderDetached = true; });
	bDetached.store(true, std::memory_order_release);
}
