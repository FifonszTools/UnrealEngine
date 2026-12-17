// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "LightComponentId.h"
#include "Lights/LightSceneProxy.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StateStream/StateStreamSceneProxyUtils.h"
#include "StateStream/LightStateStream.h"

#include <type_traits>

class ULightComponent;

/**
 * The light producers' side of the light state stream (the setup is described in StateStreamSceneProxyUtils.h), shaped as the primitive one
 * (StateStreamPrimitiveUtils.h). Producers create a light with CreateSceneProxy, given a light component or a TLightSceneDesc, and release it
 * with ReleaseSceneProxy, given the light component or a TLightProxyRelease made of the handle and proxy they hold (MakeProxyRelease), one
 * light or a batch. The renderer (FLightSceneExtension) adds a light when it consumes its entity's creation, and removes it and deletes its
 * proxy when it consumes the release.
 */
namespace UE::StateStream::Light
{
	/** The transform component of a light at LightTransform. Rigid: the light math needs unit axes, and the radius carries the size.
	 *  LightPosition is the light's world position (w=1), or a directional light's direction (w=0). */
	inline FTransformComponent MakeTransformComponent(const FTransform& LightTransform, const FVector4& LightPosition)
	{
		FTransformComponent TransformComponent;
		TransformComponent.LightToWorld = LightTransform.ToMatrixNoScale();
		TransformComponent.Position = LightPosition;
		return TransformComponent;
	}

	/** What a light's entity is created with, as FPrimitiveSceneDesc is for a primitive. EntityType is FEntity, or FInvisibleEntity for an
	 *  editor invisible stationary light. A temporary: a producer keeps the handle and the proxy pointer as two members. */
	template<typename EntityType>
	struct TLightSceneDesc
	{
		/** The light's entity type */
		using FEntityType = EntityType;

		/** The handle the entity is created in, beside the proxy pointer the producer keeps */
		TStateStreamHandle<EntityType>* EntityHandle = nullptr;

		/** The light's stable id, which the entity holds */
		FLightComponentId ComponentId;

		/** The transform the renderer adds the light with, as no proxy constructor takes one (MakeTransformComponent) */
		FTransformComponent LightTransform;

		/** GetClassTypeId(GetClass()) for a light component, GetSourceTypeId<ProducerType>() for the other producers */
		int32 SourceTypeId = 0;

		/** The mobility the proxy is built with (see GetEntityMobility) */
		EComponentMobility::Type ComponentMobility = EComponentMobility::Static;
	};

	/** A light's entity and proxy moved out of the handle and pointer their producer keeps (MakeProxyRelease), to release with
	 *  ReleaseSceneProxy, as FPrimitiveProxyRelease is for a primitive. */
	template<typename EntityType>
	struct TLightProxyRelease
	{
		/** The light's entity type */
		using FEntityType = EntityType;

		/** The entity, moved out of the producer's handle */
		TStateStreamHandle<EntityType> EntityHandle;

		/** The proxy the entity carries, which FLightSceneExtension deletes when it consumes the release */
		FLightSceneProxy* SceneProxy = nullptr;
	};

namespace Private
{
	/** True for one light (a ULightComponent pointer, a TLightSceneDesc or a TLightProxyRelease), false for a TArray or TArrayView of them. */
	template<typename LightsType>
	inline constexpr bool IsSingleLight = std::is_pointer_v<std::decay_t<LightsType>> || requires { typename std::decay_t<LightsType>::FEntityType; };

	/** One light or an array of them, as a view. */
	template<typename LightsType>
	auto MakeLightView(LightsType& Lights)
	{
		if constexpr (IsSingleLight<LightsType>)
		{
			return MakeArrayView(&Lights, 1);
		}
		else
		{
			return MakeArrayView(Lights);
		}
	}

	// Instantiated before MakeLightSceneDesc returns it by value, or MSVC warns its return convention may change (C4686).
	static_assert(sizeof(TLightSceneDesc<FEntity>) > 0);

	/** The desc of a light component's visible light: its entity in its StateStreamHandle, its transform, class and mobility. */
	ENGINE_API TLightSceneDesc<FEntity> MakeLightSceneDesc(ULightComponent* LightComponent);

	/** The proxy of a light component, which it builds itself (ULightComponent::CreateSceneProxy). */
	ENGINE_API FLightSceneProxy* BuildLightSceneProxy(ULightComponent* LightComponent);

	/** Gives the light component the proxy its visible light was created with, null without one. */
	ENGINE_API void SetLightSceneProxy(ULightComponent* LightComponent, FLightSceneProxy* SceneProxy);

	/** Releases the entity holding the light component's proxy, the visible light's or the editor invisible light's, and clears its proxy. */
	ENGINE_API void ReleaseLightComponent(ULightComponent* LightComponent);

	/** Creates one light's entity, builds its proxy and gives the proxy to the entity with its transform: the renderer adds the light with it.
	 *  Null without an entity (BuildFunc is then not called) or when the build returns no proxy. */
	template<typename EntityType, typename BuildFunction>
	FLightSceneProxy* CreateLightEntity(const FGameProxyBuilder ProxyBuilder, const TLightSceneDesc<EntityType>& SceneDesc, BuildFunction&& BuildFunc)
	{
		TStateStreamHandle<EntityType>& EntityHandle = *SceneDesc.EntityHandle;
		FLightSceneProxy* SceneProxy = BuildSceneProxy<FProxyComponent>(ProxyBuilder, EntityHandle, EntityType{ .LightComponentId = SceneDesc.ComponentId },
			Forward<BuildFunction>(BuildFunc), SceneDesc.SourceTypeId, GetEntityMobility(SceneDesc.ComponentMobility));
		if (SceneProxy)
		{
			EntityHandle.SetComponentData(CopyTemp(SceneDesc.LightTransform));
		}
		return SceneProxy;
	}

	/** Releases one light's entity: FLightSceneExtension removes the light and deletes SceneProxy when it consumes the deletion. A visible
	 *  light leaves the visible count of the scene its create counted it in, which PIE's purge of the editor scene may have replaced. */
	template<typename EntityType>
	void ReleaseLightEntity(TStateStreamHandle<EntityType>& EntityHandle, FLightSceneProxy* SceneProxy)
	{
		FStreamWriteScope WriteScope(EntityHandle.GetStateStream());
		if constexpr (std::is_same_v<EntityType, FEntity>)
		{
			if (FSceneInterface* Scene = SceneProxy ? SceneProxy->GetSceneInterface() : nullptr)
			{
				AutoRTFM::OnCommit([Scene]() { Scene->AdjustVisibleLights(-1); });
			}
		}
		EntityHandle.ReleaseEntityData();
	}
}

	/**
	 * Creates lights' entities, builds their proxies and gives each entity its proxy with its transform, in one tick: the renderer adds a light
	 * when it consumes its entity. BuildFunc(Light) builds each proxy and gets the light as given: Lights is a TLightSceneDesc<EntityType> or a
	 * ULightComponent* (its visible light, whose proxy the component keeps), or a TArray / TArrayView of either. Returns the proxy of one light,
	 * null without an entity (no producer, no renderer scene, no consumer), and nothing for a batch; without an entity BuildFunc is not called,
	 * so a producer handing over a proxy it built beforehand (FastGeo) deletes it itself. Off the game thread (FastGeo's async render state
	 * jobs) it opens the write scope itself, as the primitive helpers do. Pairs with ReleaseSceneProxy.
	 */
	template<typename LightsType, typename BuildFunction>
	auto CreateSceneProxy(const FGameProxyBuilder ProxyBuilder, LightsType&& Lights, BuildFunction&& BuildFunc)
	{
		auto LightView = Private::MakeLightView(Lights);
		using LightType = std::decay_t<decltype(LightView[0])>;

		// One tick holds the creations and their transforms.
		FStreamWriteScope WriteScope(ProxyBuilder.GameProducer);
		FEntityCreationScope CreationScope(ProxyBuilder.GameProducer);
		int32 NumVisibleLights = 0;
		FLightSceneProxy* SingleProxy = nullptr;
		for (const LightType& Light : LightView)
		{
			if constexpr (std::is_pointer_v<LightType>)
			{
				static_assert(std::is_same_v<LightType, ULightComponent*>, "A light is a ULightComponent* or a TLightSceneDesc");
				ULightComponent* LightComponent = Light;
				SingleProxy = Private::CreateLightEntity(ProxyBuilder, Private::MakeLightSceneDesc(LightComponent),
					[&BuildFunc, LightComponent]() { return BuildFunc(LightComponent); });
				Private::SetLightSceneProxy(LightComponent, SingleProxy);
				NumVisibleLights += SingleProxy ? 1 : 0;
			}
			else
			{
				SingleProxy = Private::CreateLightEntity(ProxyBuilder, Light, [&BuildFunc, &Light]() { return BuildFunc(Light); });
				if constexpr (std::is_same_v<typename LightType::FEntityType, FEntity>)
				{
					NumVisibleLights += SingleProxy ? 1 : 0;
				}
			}
		}
		if (NumVisibleLights > 0)
		{
			// Counted as they register, as the scene's light add did: the renderer adds them at a later scene update. An FScene atomic.
			AutoRTFM::OnCommit([Scene = ProxyBuilder.ProxyScene, NumVisibleLights]() { Scene->AdjustVisibleLights(NumVisibleLights); });
		}
		if constexpr (Private::IsSingleLight<LightsType>)
		{
			return SingleProxy;
		}
	}

	/** Same, for light components, each building its own proxy: Lights is a ULightComponent* or a TArray / TArrayView of them. */
	template<typename LightsType>
	auto CreateSceneProxy(const FGameProxyBuilder ProxyBuilder, LightsType&& Lights)
	{
		return CreateSceneProxy(ProxyBuilder, Lights, [](ULightComponent* LightComponent) { return Private::BuildLightSceneProxy(LightComponent); });
	}

	/** Moves the light's entity out of EntityHandle and its proxy out of SceneProxy, clearing both, into a release for ReleaseSceneProxy: for
	 *  producers that are not light components (Mass, FastGeo), as MakeProxyRelease is for a primitive's scene data. */
	template<typename EntityType>
	TLightProxyRelease<EntityType> MakeProxyRelease(TStateStreamHandle<EntityType>& EntityHandle, FLightSceneProxy*& SceneProxy)
	{
		TLightProxyRelease<EntityType> ProxyRelease{ .EntityHandle = MoveTemp(EntityHandle), .SceneProxy = SceneProxy };
		SceneProxy = nullptr;
		return ProxyRelease;
	}

	/**
	 * Releases lights' entities: FLightSceneExtension removes each light and deletes its proxy when it consumes the deletion. Lights is a
	 * ULightComponent* (whichever of its entities holds its proxy, the visible or the editor invisible one, and its proxy pointer is cleared),
	 * a TLightProxyRelease<EntityType> (MakeProxyRelease), or a TArray / TArrayView of either. Off the game thread (FastGeo's async render
	 * state jobs) it opens the write scope itself, as the primitive helpers do.
	 */
	template<typename LightsType>
	void ReleaseSceneProxy(LightsType&& Lights)
	{
		auto LightView = Private::MakeLightView(Lights);
		using LightType = std::decay_t<decltype(LightView[0])>;
		for (LightType& Light : LightView)
		{
			if constexpr (std::is_pointer_v<LightType>)
			{
				static_assert(std::is_same_v<LightType, ULightComponent*>, "A light is a ULightComponent* or a TLightProxyRelease");
				Private::ReleaseLightComponent(Light);
			}
			else
			{
				Private::ReleaseLightEntity(Light.EntityHandle, Light.SceneProxy);
			}
		}
	}
}
