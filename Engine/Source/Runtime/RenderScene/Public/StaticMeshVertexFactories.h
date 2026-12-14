// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "LocalVertexFactory.h"

#include <atomic>

#define UE_API RENDERSCENE_API

struct FStaticMeshVertexBuffers;

/** The per-mesh values a static mesh's vertex factories are set up with, which the owning mesh provides. */
struct FStaticMeshVertexFactoryInitParams
{
	/** The UV channel the light map reads. Clamped to the vertex buffer's last UV channel. */
	uint32 LightMapCoordinateIndex = 0;

	/** Whether the vertex factories render a Nanite mesh's reduced fallback. Only editor builds keep it. */
	bool bIsCoarseProxy = false;
};

/** The vertex factories one LOD of a static mesh renders with. */
struct FStaticMeshVertexFactories
{
	FStaticMeshVertexFactories(ERHIFeatureLevel::Type InFeatureLevel)
		: VertexFactory(InFeatureLevel, "FStaticMeshVertexFactories")
		, VertexFactoryOverrideColorVertexBuffer(InFeatureLevel, "FStaticMeshVertexFactories_Override")
		, SplineVertexFactory(nullptr)
		, SplineVertexFactoryOverrideColorVertexBuffer(nullptr)
	{
		// FLocalVertexFactory::InitRHI requires valid current feature level to setup streams properly
		check(InFeatureLevel < ERHIFeatureLevel::Num);
	}

	UE_API ~FStaticMeshVertexFactories();

	/** The vertex factory used when rendering this mesh. */
	FLocalVertexFactory VertexFactory;

	/** The vertex factory used when rendering this mesh with vertex colors. This is lazy init.*/
	FLocalVertexFactory VertexFactoryOverrideColorVertexBuffer;

	/** The spline mesh vertex factory, created on first use by a spline mesh. Owned here and deleted through the base class. */
	FLocalVertexFactory* SplineVertexFactory;

	/** The spline mesh vertex factory used with vertex colors, created on first use by a spline mesh. Owned here and deleted through the base class. */
	FLocalVertexFactory* SplineVertexFactoryOverrideColorVertexBuffer;

	/**
	 * Initialization can happen from multiple threads. Use a mask to keep track:
	 * 1 = SplineVertexFactory
	 * 2 = SplineVertexFactoryOverrideColorVertexBuffer
	*/
	std::atomic<uint8> SplineVertexFactoryInitializedMask = 0;

	/**
	* Initializes a vertex factory for rendering this static mesh
	*
	* @param	InOutVertexFactory				The vertex factory to configure
	* @param	InitParams						The owning mesh's values
	* @param	bInOverrideColorVertexBuffer	If true, make a vertex factory ready for per-instance colors
	*/
	UE_API void InitVertexFactory(const FStaticMeshVertexBuffers& VertexBuffers, FLocalVertexFactory& InOutVertexFactory, uint32 LODIndex, const FStaticMeshVertexFactoryInitParams& InitParams, bool bInOverrideColorVertexBuffer);

	/** Initializes all rendering resources. */
	UE_API void InitResources(const FStaticMeshVertexBuffers& VertexBuffers, uint32 LODIndex, const FStaticMeshVertexFactoryInitParams& InitParams);

	/** Releases all rendering resources. */
	UE_API void ReleaseResources();
};

using FStaticMeshVertexFactoriesArray = TArray<FStaticMeshVertexFactories>;

#undef UE_API
