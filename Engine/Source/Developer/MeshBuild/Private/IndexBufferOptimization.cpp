// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "IndexBufferOptimization.h"

#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"

#include "NvTriStrip.h"
#include "forsythtriangleorderoptimizer.h"

namespace BuildOptimizationThirdParty
{
	// CVars
	static TAutoConsoleVariable<int32> CVarTriangleOrderOptimization(
		TEXT("r.TriangleOrderOptimization"),
		1,
		TEXT("Controls the algorithm to use when optimizing the triangle order for the post-transform cache.\n")
		TEXT("0: Use NVTriStrip (slower)\n")
		TEXT("1: Use Forsyth algorithm (fastest)(default)")
		TEXT("2: No triangle order optimization. (least efficient, debugging purposes only)"),
		ECVF_Default);

	namespace NvTriStripHelper
	{
		/**
		* Converts 16 bit indices to 32 bit prior to passing them into the real GenerateStrips util method
		*/
		void GenerateStrips(
			const uint8* Indices,
			bool Is32Bit,
			const uint32 NumIndices,
			PrimitiveGroup** PrimGroups,
			uint32* NumGroups
		)
		{
			if (Is32Bit)
			{
				GenerateStrips((uint32*)Indices, NumIndices, PrimGroups, NumGroups);
			}
			else
			{
				// convert to 32 bit
				uint32 Idx;
				TArray<uint32> NewIndices;
				NewIndices.AddUninitialized(NumIndices);
				for (Idx = 0; Idx < NumIndices; ++Idx)
				{
					NewIndices[Idx] = ((uint16*)Indices)[Idx];
				}
				GenerateStrips(NewIndices.GetData(), NumIndices, PrimGroups, NumGroups);
			}

		}

		/**
		* Orders a triangle list for better vertex cache coherency.
		*
		* *** WARNING: This is safe to call for multiple threads IF AND ONLY IF all
		* threads call SetListsOnly(true) and SetCacheSize(CACHESIZE_GEFORCE3). If
		* NvTriStrip is ever used with different settings the library will need
		* some modifications to be thread-safe. ***
		*/
		template<typename IndexDataType, typename Allocator>
		void CacheOptimizeIndexBuffer(TArray<IndexDataType, Allocator>& Indices)
		{
			static_assert(sizeof(IndexDataType) == 2 || sizeof(IndexDataType) == 4, "Indices must be short or int.");

			PrimitiveGroup*	PrimitiveGroups = NULL;
			uint32			NumPrimitiveGroups = 0;
			bool Is32Bit = sizeof(IndexDataType) == 4;

			SetListsOnly(true);
			SetCacheSize(CACHESIZE_GEFORCE3);

			GenerateStrips((uint8*)Indices.GetData(), Is32Bit, Indices.Num(), &PrimitiveGroups, &NumPrimitiveGroups);

			Indices.Empty();
			Indices.AddUninitialized(PrimitiveGroups->numIndices);

			if (Is32Bit)
			{
				FMemory::Memcpy(Indices.GetData(), PrimitiveGroups->indices, Indices.Num() * sizeof(IndexDataType));
			}
			else
			{
				for (uint32 I = 0; I < PrimitiveGroups->numIndices; ++I)
				{
					Indices[I] = (uint16)PrimitiveGroups->indices[I];
				}
			}

			delete[] PrimitiveGroups;
		}
	}

	namespace ForsythHelper
	{
		void OptimizeFaces(
			const uint8* Indices,
			bool Is32Bit,
			const uint32 NumIndices,
			uint32 NumVertices,
			uint32* OutIndices,
			uint16 CacheSize
		)
		{
			if (Is32Bit)
			{
				Forsyth::OptimizeFaces((uint32*)Indices, NumIndices, NumVertices, OutIndices, CacheSize);
			}
			else
			{
				// convert to 32 bit
				uint32 Idx;
				TArray<uint32> NewIndices;
				NewIndices.AddUninitialized(NumIndices);
				for (Idx = 0; Idx < NumIndices; ++Idx)
				{
					NewIndices[Idx] = ((uint16*)Indices)[Idx];
				}
				Forsyth::OptimizeFaces(NewIndices.GetData(), NumIndices, NumVertices, OutIndices, CacheSize);
			}

		}

		template<typename IndexDataType, typename Allocator>
		void CacheOptimizeIndexBuffer(TArray<IndexDataType, Allocator>& Indices)
		{
			static_assert(sizeof(IndexDataType) == 2 || sizeof(IndexDataType) == 4, "Indices must be short or int.");
			bool Is32Bit = sizeof(IndexDataType) == 4;

			// Count the number of vertices
			uint32 NumVertices = 0;
			for (int32 Index = 0; Index < Indices.Num(); ++Index)
			{
				if (Indices[Index] > NumVertices)
				{
					NumVertices = Indices[Index];
				}
			}
			NumVertices += 1;

			TArray<uint32> OptimizedIndices;
			OptimizedIndices.AddUninitialized(Indices.Num());
			uint16 CacheSize = 32;
			OptimizeFaces((uint8*)Indices.GetData(), Is32Bit, Indices.Num(), NumVertices, OptimizedIndices.GetData(), CacheSize);

			if (Is32Bit)
			{
				FMemory::Memcpy(Indices.GetData(), OptimizedIndices.GetData(), Indices.Num() * sizeof(IndexDataType));
			}
			else
			{
				for (int32 I = 0; I < OptimizedIndices.Num(); ++I)
				{
					Indices[I] = (uint16)OptimizedIndices[I];
				}
			}
		}
	}

	void CacheOptimizeIndexBuffer(TArray<uint16>& Indices)
	{
		bool bDisableTriangleOrderOptimization = (CVarTriangleOrderOptimization.GetValueOnAnyThread(true) == 2);
		bool bUsingNvTriStrip = !bDisableTriangleOrderOptimization && (CVarTriangleOrderOptimization.GetValueOnAnyThread(true) == 0);

		if (bUsingNvTriStrip)
		{
			NvTriStripHelper::CacheOptimizeIndexBuffer(Indices);
		}
		else if (!bDisableTriangleOrderOptimization)
		{
			ForsythHelper::CacheOptimizeIndexBuffer(Indices);
		}
	}

	void CacheOptimizeIndexBuffer(TArray<uint32>& Indices)
	{
		bool bDisableTriangleOrderOptimization = (CVarTriangleOrderOptimization.GetValueOnAnyThread(true) == 2);
		bool bUsingNvTriStrip = !bDisableTriangleOrderOptimization && (CVarTriangleOrderOptimization.GetValueOnAnyThread(true) == 0);

		if (bUsingNvTriStrip)
		{
			NvTriStripHelper::CacheOptimizeIndexBuffer(Indices);
		}
		else if (!bDisableTriangleOrderOptimization)
		{
			ForsythHelper::CacheOptimizeIndexBuffer(Indices);
		}
	}
}

// Readers outside this file call this instead of finding the CVar by name: the call also keeps this file, and so the
// CVar's registration, in builds that link the module statically.
int32 UE::MeshBuild::GetTriangleOrderOptimization()
{
	return BuildOptimizationThirdParty::CVarTriangleOrderOptimization.GetValueOnAnyThread();
}
