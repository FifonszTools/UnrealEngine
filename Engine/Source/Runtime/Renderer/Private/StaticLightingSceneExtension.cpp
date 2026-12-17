// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticLightingSceneExtension.h"

#include "Components/LightComponent.h"
#include "LightSceneExtension.h"

IMPLEMENT_SCENE_EXTENSION(FStaticLightingSceneExtension);

namespace UE::SceneExtension::StaticLighting::Private
{

/** Uploads a stationary light's build data into its component's depth map. */
void UploadDepthMap(FRHICommandListBase& RHICmdList, const UE::StateStream::Light::FStaticShadowDepthMapComponent& ComponentData)
{
	FStaticShadowDepthMap* DepthMap = ComponentData.DepthMap;
	// Uploaded from build data invalidated since: released here, in stream order with the new upload. A release render command
	// sent by the component could run after this upload, from a scene update that consumes the recreated entity first.
	if (DepthMap->UploadedGeneration != ComponentData.Generation)
	{
		DepthMap->ReleaseResource();
		DepthMap->UploadedGeneration = ComponentData.Generation;
	}
	DepthMap->Data = ComponentData.Data;
	// Nothing to upload when the map is already initialized, as BeginInitResource did.
	DepthMap->InitResource(RHICmdList);
}

} // namespace UE::SceneExtension::StaticLighting::Private

void FStaticLightingSceneExtension::InitExtension(FScene& InScene)
{
#if WITH_EDITOR
	if (FStateStreamSceneExtension* StateStreamExtension = InScene.GetExtensionPtr<FStateStreamSceneExtension>())
	{
		StateStreamExtension->AddStateStreams<UE::StateStream::Light::FInvisibleEntity>();
	}
#endif
}

void FStaticLightingSceneExtension::UploadDepthMaps(FRHICommandListBase& RHICmdList)
{
	using namespace UE::SceneExtension::StaticLighting::Private;

	UE::StateStream::FRenderStateStreamConsumer* Consumer = UE::StateStream::GetRenderConsumer(&Scene);
	if (!Consumer)
	{
		return;
	}

	using FLightContext = UE::StateStream::TRenderConsumerContext<UE::StateStream::Light::FEntity>;
	Consumer->ForeachDirtyComponents([&RHICmdList](const UE::StateStream::Light::FStaticShadowDepthMapComponent& ComponentData, const FLightContext&)
	{
		UploadDepthMap(RHICmdList, ComponentData);
	});

#if WITH_EDITOR
	using FInvisibleLightEntity = UE::StateStream::Light::FInvisibleEntity;
	using FInvisibleLightContext = UE::StateStream::TEntityConsumerContext<FInvisibleLightEntity>;
	// An entity created and deleted within one window uploads nothing: a later one carries the current data.
	Consumer->ForeachCreatedEntities([&RHICmdList, Consumer](const FInvisibleLightEntity&, const FInvisibleLightContext& Context)
	{
		UE::StateStream::Light::FStaticShadowDepthMapComponent DepthMapComponent;
		if (!Context.bIsDeleted && Consumer->ExtractComponentData<FInvisibleLightEntity>(Context.EntityIndex, DepthMapComponent))
		{
			UploadDepthMap(RHICmdList, DepthMapComponent);
		}
	});
#endif
}
