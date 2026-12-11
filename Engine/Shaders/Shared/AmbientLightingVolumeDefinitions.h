// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*================================================================================================
	AmbientLightingVolumeDefinitions.h: Used in shaders and C++ code to define common constants
	!!! Changing this file requires recompilation of the engine !!!
=================================================================================================*/
#pragma once

// Maximum number of ambient lighting volume instances submitted to the GPU per view.
// Instances are stored in a uniform block of the per view "ALV" uniform buffer (see FAmbientLightingVolumeUniformParameters).
#define ALV_MAX_INSTANCE_COUNT			64

// Number of uint4 used to store a single instance (see FAmbientLightingVolumeGPUInstanceData).
#define ALV_UINT4_PER_INSTANCE			6

// Number of zeroed null instances at the start of the instance uniform block, so that world culling can store 0 for an empty slot and shaders can sample it without a branch.
#define ALV_NULL_INSTANCE_COUNT			1

// Total uint4 count of the per view instance uniform block (390 uint4 = 6240 bytes).
#define ALV_INSTANCE_DATA_UINT4_COUNT	((ALV_NULL_INSTANCE_COUNT + ALV_MAX_INSTANCE_COUNT) * ALV_UINT4_PER_INSTANCE)

// Number of float4 used to store the culling data of a single instance, holding the min then the max of its translated world space AABB.
#define ALV_CULLING_FLOAT4_PER_INSTANCE	2

// Largest number of volumes per voxel that the compact layout stores in a single texel instead of building a per voxel list.
// Also the largest supported value of r.AmbientLightingVolume.FixedVolumesPerVoxel.
#define ALV_COMPACT_LAYOUT_MAX_VOLUMES_PER_VOXEL	2

// Number of bits used by each instance index in a compact layout texel, enough for indices up to ALV_MAX_INSTANCE_COUNT.
#define ALV_COMPACT_LAYOUT_INSTANCE_INDEX_BITS	8
