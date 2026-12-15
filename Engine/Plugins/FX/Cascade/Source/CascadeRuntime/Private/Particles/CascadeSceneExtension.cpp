// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Particles/CascadeSceneExtension.h"

#if WITH_CASCADE_SCENE_EXTENSION

#include "Components/VectorFieldComponent.h"
#include "DistanceField/DistanceFieldSceneExtension.h"
#include "FXRenderingUtils.h"
#include "FXSystem.h"
#include "GPUSortManagerSceneExtension.h"
#include "Particles/FXSystemPrivate.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "ShowFlags/EditorShowFlags.h"

IMPLEMENT_SCENE_EXTENSION(FCascadeSceneExtension);

BEGIN_SHADER_PARAMETER_STRUCT(FCascadeSceneExtensionPassParameters, )
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
END_SHADER_PARAMETER_STRUCT()

namespace UE::Cascade::SceneExtension::Private
{
	/** Placeholder in the FX system set so component lookups, ticking, debug draw, vector fields and pending kill reach the extension's FX system. Remove with the FX system interface path. */
	class FFXSystemStub : public FFXSystemInterface
	{
	public:
		static inline const FName StubName = FName(TEXT("CascadeSceneExtensionFXSystemStub"));

		virtual FFXSystemInterface* GetInterface(const FName& InName) override
		{
			if (InName == StubName)
			{
				return this;
			}
			return InName == FFXSystem::Name ? FindFXSystem() : nullptr;
		}

		virtual void OnMarkPendingKill() override
		{
			if (FSceneInterface* OwnerScene = GetSceneInterface())
			{
				FCascadeSceneExtension::DetachFromWorld_GameThread(*OwnerScene);
			}
			FFXSystemInterface::OnMarkPendingKill();
		}

		virtual void Tick(UWorld* World, float DeltaSeconds) override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->Tick(World, DeltaSeconds);
			}
		}

#if WITH_EDITOR
		virtual void Suspend() override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->Suspend();
			}
		}

		virtual void Resume() override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->Resume();
			}
		}
#endif

		virtual void DrawDebug(FCanvas* Canvas) override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->DrawDebug(Canvas);
			}
		}

		virtual void AddVectorField(UVectorFieldComponent* VectorFieldComponent) override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->AddVectorField(VectorFieldComponent);
			}
		}

		virtual void RemoveVectorField(UVectorFieldComponent* VectorFieldComponent) override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->RemoveVectorField(VectorFieldComponent);
			}
			else
			{
				// Detached: pending kill frees the instance, as FFXSystem::RemoveVectorField does.
				VectorFieldComponent->VectorFieldInstance = nullptr;
			}
		}

		virtual void UpdateVectorField(UVectorFieldComponent* VectorFieldComponent) override
		{
			if (FFXSystem* FXSystem = FindFXSystem())
			{
				FXSystem->UpdateVectorField(VectorFieldComponent);
			}
		}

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
		FFXSystem* FindFXSystem() const
		{
			FSceneInterface* OwnerScene = GetSceneInterface();
			return OwnerScene ? FCascadeSceneExtension::FindFXSystem(*OwnerScene) : nullptr;
		}
	};

	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FCascadeSceneExtension);

	public:
		FRenderer(FSceneRendererBase& InSceneRenderer, FFXSystem& InFXSystem)
			: ISceneExtensionRenderer(InSceneRenderer)
			, FXSystem(InFXSystem)
		{
			if (FXSystem.RequiresEarlyViewUniformBuffer())
			{
				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				InSceneRenderer.OnEarlyViewUniformBufferCreated.AddRaw(this, &FRenderer::OnEarlyViewUniformBufferCreated);
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}
		}

		virtual void Begin(FSceneRendererBase* InRenderer) override
		{
			FDistanceFieldSceneRenderer* DistanceFieldRenderer = FXSystem.UsesGlobalDistanceField() ? InRenderer->GetSceneExtensionsRenderers().GetRendererPtr<FDistanceFieldSceneRenderer>() : nullptr;
			if (DistanceFieldRenderer)
			{
				DistanceFieldRenderer->RequestGlobalDistanceField();
			}
		}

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
			FXSystem.PreInitViews(GraphBuilder, SceneRenderer.Views[0].AllowGPUParticleUpdate() && !IsHitProxyRenderer(), AllLinkedFamilies, &SceneRenderer.ViewFamily);
		}

		virtual void PostGatherDynamicMeshElements(FRDGBuilder& GraphBuilder) override
		{
			FSceneRenderer& SceneRenderer = GetFullSceneRenderer();
			if (SceneRenderer.Views.Num() > 0)
			{
				// Linked view families share the simulation, only the head link advances it. Mobile has always advanced it.
				const bool bIsMobile = IsMobile(SceneRenderer);
				const bool bAllowGPUSimulationUpdate = !IsHitProxyRenderer() && (bIsMobile || SceneRenderer.IsHeadLink());
				FXSystem.PreRender(GraphBuilder, SceneRenderer.GetSceneViews(), SceneRenderer.GetSceneUniforms(), bAllowGPUSimulationUpdate);
			}
		}

		virtual void PostRenderOpaque(FRDGBuilder& GraphBuilder) override
		{
			FSceneRenderer& SceneRenderer = GetFullSceneRenderer();
			if (SceneRenderer.Views.Num() == 0)
			{
				return;
			}

			// Depth buffer collision reads the scene textures; the deferred renderer has always provided them, mobile has not.
			const bool bSetSceneTextures = !IsHitProxyRenderer() && !IsMobile(SceneRenderer);
			FCascadeSceneExtensionPassParameters* PassParameters = nullptr;
			const ERDGPassFlags PassFlags = ERDGPassFlags::Compute | ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull;
			FFXSystem* FXSystemPtr = &FXSystem;
			if (bSetSceneTextures)
			{
				PassParameters = GraphBuilder.AllocParameters<FCascadeSceneExtensionPassParameters>();
				PassParameters->SceneTextures = UE::FXRenderingUtils::GetOrCreateSceneTextureUniformBuffer(GraphBuilder, SceneRenderer.GetSceneViews(), SceneRenderer.FeatureLevel);
				GraphBuilder.AddPass(RDG_EVENT_NAME("CascadeSetSceneTexturesUniformBuffer"), PassParameters, PassFlags, [PassParameters, FXSystemPtr](FRHICommandListImmediate&)
				{
					FXSystemPtr->SetSceneTexturesUniformBuffer(PassParameters->SceneTextures->GetRHIRef());
				});
			}

			FXSystem.PostRenderOpaque(GraphBuilder, SceneRenderer.GetSceneViews(), SceneRenderer.GetSceneUniforms(), !IsHitProxyRenderer());

			if (bSetSceneTextures)
			{
				// Same parameters to extend the scene textures' lifetime over the simulation.
				GraphBuilder.AddPass(RDG_EVENT_NAME("CascadeUnsetSceneTexturesUniformBuffer"), PassParameters, PassFlags, [FXSystemPtr](FRHICommandListImmediate&)
				{
					FXSystemPtr->SetSceneTexturesUniformBuffer({});
				});
			}
		}

	private:
		// These hooks are only called by FSceneRenderer paths.
		FSceneRenderer& GetFullSceneRenderer() { return static_cast<FSceneRenderer&>(GetSceneRenderer()); }

		bool IsHitProxyRenderer() { return GetFullSceneRenderer().ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies; }

		static bool IsMobile(const FSceneRenderer& SceneRenderer) { return GetFeatureLevelShadingPath(SceneRenderer.FeatureLevel) == EShadingPath::Mobile; }

		void OnEarlyViewUniformBufferCreated(FRDGBuilder& GraphBuilder)
		{
			FXSystem.PostInitViews(GraphBuilder, GetFullSceneRenderer().GetSceneViews(), !IsHitProxyRenderer());
		}

		FFXSystem& FXSystem;
	};
}

FFXSystemInterface* UE::Cascade::SceneExtension::CreateFXSystemStub()
{
	return new Private::FFXSystemStub();
}

bool FCascadeSceneExtension::ShouldCreateExtension(FScene& InScene)
{
	// Follow the FX system set's decision so a scene never has both an extension and a set-owned FX system.
	FFXSystemInterface* SceneFXSystem = InScene.GetFXSystem();
	return SceneFXSystem && SceneFXSystem->GetInterface(UE::Cascade::SceneExtension::Private::FFXSystemStub::StubName) != nullptr;
}

FCascadeSceneExtension::FCascadeSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
{
}

FCascadeSceneExtension::~FCascadeSceneExtension() = default;

void FCascadeSceneExtension::InitExtension(FScene& InScene)
{
	FFXSystem* NewFXSystem = new FFXSystem(InScene.GetFeatureLevel(), InScene.GetShaderPlatform(), InScene.GetExtension<FGPUSortManagerSceneExtension>().GetManager());
	NewFXSystem->SetSceneInterface(&InScene);
	NewFXSystem->SetScene(&InScene);
	FXSystemOwner = MakeShareable(NewFXSystem, [](FFXSystem* FXSystemToDelete)
	{
		ENQUEUE_RENDER_COMMAND(CascadeSceneExtensionDeleteFXSystem)([FXSystemToDelete](FRHICommandListImmediate&)
		{
			delete FXSystemToDelete;
		});
	});
	FXSystem = NewFXSystem;
}

ISceneExtensionRenderer* FCascadeSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	check(IsInRenderingThread());
	if (FXSystem == nullptr || bRenderDetached)
	{
		return nullptr;
	}
	return new UE::Cascade::SceneExtension::Private::FRenderer(InSceneRenderer, *FXSystem);
}

FFXSystem* FCascadeSceneExtension::FindFXSystem(FSceneInterface& InScene)
{
	FScene* RenderScene = InScene.GetRenderScene();
	FCascadeSceneExtension* Extension = RenderScene ? RenderScene->GetExtensionPtr<FCascadeSceneExtension>() : nullptr;
	if (Extension == nullptr)
	{
		return nullptr;
	}
	// Rendering reads the flag set in queue order, so frames queued before the detach still find the FX system.
	const bool bIsDetached = IsInParallelRenderingThread() ? Extension->bRenderDetached : Extension->bDetached.load(std::memory_order_acquire);
	return bIsDetached ? nullptr : Extension->FXSystem;
}

void FCascadeSceneExtension::DetachFromWorld_GameThread(FSceneInterface& InScene)
{
	FScene* RenderScene = InScene.GetRenderScene();
	if (FCascadeSceneExtension* Extension = RenderScene ? RenderScene->GetExtensionPtr<FCascadeSceneExtension>() : nullptr)
	{
		Extension->Detach_GameThread();
	}
}

void FCascadeSceneExtension::Detach_GameThread()
{
	check(IsInGameThread());
	if (FXSystem == nullptr || bDetached.load(std::memory_order_relaxed))
	{
		return;
	}
	// Mark pending kill before setting either flag: components find their FX system through the lookup, and render commands run inline without a render thread.
	FFXSystemInterface::MarkPendingKill(FXSystem);
	ENQUEUE_RENDER_COMMAND(FCascadeSceneExtensionDetach)([this](FRHICommandListImmediate&) { bRenderDetached = true; });
	bDetached.store(true, std::memory_order_release);
}

#endif // WITH_CASCADE_SCENE_EXTENSION
