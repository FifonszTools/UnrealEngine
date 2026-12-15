// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshNaniteCacheIds.h"

#if WITH_EDITOR

namespace UE::StaticMesh
{

const DerivedData::FCacheBucket& GetNaniteMeshCacheBucket()
{
	static const DerivedData::FCacheBucket Bucket(ANSITEXTVIEW("NaniteMesh"));
	return Bucket;
}

const DerivedData::FValueId& GetNaniteResourcesValueId()
{
	static const DerivedData::FValueId Id = DerivedData::FValueId::FromName(ANSITEXTVIEW("NaniteResources"));
	return Id;
}

const DerivedData::FValueId& GetNaniteStreamingDataValueId()
{
	static const DerivedData::FValueId Id = DerivedData::FValueId::FromName(ANSITEXTVIEW("NaniteStreamingData"));
	return Id;
}

const DerivedData::FValueId& GetNaniteFallbackMeshValueId()
{
	static const DerivedData::FValueId Id = DerivedData::FValueId::FromName(ANSITEXTVIEW("FallbackMesh"));
	return Id;
}

const DerivedData::FValueId& GetNaniteRayTracingFallbackMeshValueId()
{
	static const DerivedData::FValueId Id = DerivedData::FValueId::FromName(ANSITEXTVIEW("RayTracingFallbackMesh"));
	return Id;
}

const DerivedData::FValueId& GetNaniteBuildInfoValueId()
{
	static const DerivedData::FValueId Id = DerivedData::FValueId::FromName(ANSITEXTVIEW("BuildInfo"));
	return Id;
}

} // namespace UE::StaticMesh

#endif // WITH_EDITOR
