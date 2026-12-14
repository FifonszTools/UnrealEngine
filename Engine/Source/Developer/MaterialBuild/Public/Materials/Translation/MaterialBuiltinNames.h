// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "UObject/NameTypes.h"

// The names of the material builtins of BaseMaterialBuiltins.ini that engine code emits by name, with
// FMaterialEmitter::Builtin. The file declares what each one is and returns.
namespace MaterialBuiltins
{
	// View
	inline const FLazyName CameraVector(TEXT("CameraVector"));
	inline const FLazyName ReflectionVector(TEXT("ReflectionVector"));
	inline const FLazyName ViewportUV(TEXT("ViewportUV"));
	inline const FLazyName MaterialTextureMipBias(TEXT("MaterialTextureMipBias"));
	inline const FLazyName MaterialTextureDerivativeMultiply(TEXT("MaterialTextureDerivativeMultiply"));
	inline const FLazyName PixelPosition(TEXT("PixelPosition"));
	inline const FLazyName PixelDepth(TEXT("PixelDepth"));
	inline const FLazyName DeltaTime(TEXT("DeltaTime"));
	inline const FLazyName EyeAdaptationInverse(TEXT("EyeAdaptationInverse"));
	inline const FLazyName DepthOfFieldFunction(TEXT("DepthOfFieldFunction"));

	// Geometry
	inline const FLazyName VertexColor(TEXT("VertexColor"));
	inline const FLazyName VertexNormal(TEXT("VertexNormal"));
	inline const FLazyName VertexTangent(TEXT("VertexTangent"));
	inline const FLazyName TangentToWorld(TEXT("TangentToWorld"));
	inline const FLazyName PreSkinnedPosition(TEXT("PreSkinnedPosition"));

	// Bounds
	inline const FLazyName ObjectLocalBoundsMin(TEXT("ObjectLocalBoundsMin"));
	inline const FLazyName ObjectLocalBoundsMax(TEXT("ObjectLocalBoundsMax"));
	inline const FLazyName PreSkinnedLocalBoundsHalf(TEXT("PreSkinnedLocalBoundsHalf"));
	inline const FLazyName PreSkinnedLocalBoundsFull(TEXT("PreSkinnedLocalBoundsFull"));
	inline const FLazyName PreSkinnedLocalBoundsMin(TEXT("PreSkinnedLocalBoundsMin"));
	inline const FLazyName PreSkinnedLocalBoundsMax(TEXT("PreSkinnedLocalBoundsMax"));

	// Particles
	inline const FLazyName ParticleSubUVCoords0(TEXT("ParticleSubUVCoords0"));
	inline const FLazyName ParticleSubUVCoords1(TEXT("ParticleSubUVCoords1"));
	inline const FLazyName ParticleSubUVLerp(TEXT("ParticleSubUVLerp"));

	// Decals
	inline const FLazyName DecalMipmapLevel(TEXT("DecalMipmapLevel"));

	// Transforms
	inline const FLazyName PreViewTranslation(TEXT("GetPreViewTranslation"));
	inline const FLazyName LocalToWorldDF(TEXT("GetLocalToWorldDF"));
	inline const FLazyName WorldToLocalDF(TEXT("GetWorldToLocalDF"));
	inline const FLazyName WorldToLocal(TEXT("GetWorldToLocal"));
	inline const FLazyName TranslatedWorldToCameraView(TEXT("TranslatedWorldToCameraView"));
	inline const FLazyName TranslatedWorldToView(TEXT("TranslatedWorldToView"));
	inline const FLazyName CameraViewToTranslatedWorld(TEXT("CameraViewToTranslatedWorld"));
	inline const FLazyName ViewToTranslatedWorld(TEXT("ViewToTranslatedWorld"));
	inline const FLazyName WorldToParticle(TEXT("GetWorldToParticle"));
	inline const FLazyName ParticleToWorld(TEXT("GetParticleToWorld"));
	inline const FLazyName WorldToInstance(TEXT("GetWorldToInstance"));
	inline const FLazyName WorldToInstanceDF(TEXT("GetWorldToInstanceDF"));
	inline const FLazyName InstanceToWorldDF(TEXT("GetInstanceToWorldDF"));
	inline const FLazyName InstanceToWorld(TEXT("GetInstanceToWorld"));
}

#endif // WITH_EDITOR
