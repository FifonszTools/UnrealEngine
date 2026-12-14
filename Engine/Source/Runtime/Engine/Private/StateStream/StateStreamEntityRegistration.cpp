// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityStateStream.h"
#include "StateStream/AmbientLightingVolumeStateStream.h"
#include "StateStream/ExponentialHeightFogStateStream.h"
#include "StateStream/LightStateStream.h"
#include "StateStream/LocalFogVolumeStateStream.h"
#include "StateStream/PrimitiveStateStream.h"
#include "StateStream/SkyAtmosphereStateStream.h"
#include "StateStream/SkyLightStateStream.h"
#include "StateStream/StateStreamSceneProxyUtils.h"
#include "StateStream/StateStreamTypes.h"
#include "StateStream/VolumetricCloudStateStream.h"

#include <atomic>

namespace UE::StateStream
{
	uint64 MakeEntitySerial()
	{
		static std::atomic<uint64> GEntitySerial = 0;
		uint64 Serial = 0;
		AutoRTFM::Open([&Serial]() { Serial = ++GEntitySerial; });
		return Serial;
	}
}

/** Registration of the light entity state streams */
REGISTER_ENTITY_STATE_STREAM(LightStateStream, UE::StateStream::Light::FEntity, UE::StateStream::FGameProducerType)
#if WITH_EDITOR
REGISTER_ENTITY_STATE_STREAM(InvisibleLightStateStream, UE::StateStream::Light::FInvisibleEntity, UE::StateStream::FGameProducerType)
#endif

REGISTER_ENTITY_STATE_STREAM(SkyLightStateStream, UE::StateStream::SkyLight::FEntity, UE::StateStream::FGameProducerType)
REGISTER_ENTITY_STATE_STREAM(LocalFogVolumeStateStream, UE::StateStream::LocalFogVolume::FEntity, UE::StateStream::FGameProducerType)
REGISTER_ENTITY_STATE_STREAM(SkyAtmosphereStateStream, UE::StateStream::SkyAtmosphere::FEntity, UE::StateStream::FGameProducerType)
REGISTER_ENTITY_STATE_STREAM(VolumetricCloudStateStream, UE::StateStream::VolumetricCloud::FEntity, UE::StateStream::FGameProducerType)
REGISTER_ENTITY_STATE_STREAM(AmbientLightingVolumeStateStream, UE::StateStream::AmbientLightingVolume::FEntity, UE::StateStream::FGameProducerType)
REGISTER_ENTITY_STATE_STREAM(ExponentialHeightFogStateStream, UE::StateStream::ExponentialHeightFog::FEntity, UE::StateStream::FGameProducerType)

/** Registration of the primitive entity state stream */
REGISTER_ENTITY_STATE_STREAM(PrimitiveStateStream, UE::StateStream::Primitive::FEntity, UE::StateStream::FGameProducerType)
