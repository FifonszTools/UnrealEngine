// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "ThirdPartyBuildOptimizationHelper.h"
#include "CoreMinimal.h"
#include "CoreTypes.h"

#ifndef _SILENCE_STDEXT_HASH_DEPRECATION_WARNINGS
#define _SILENCE_STDEXT_HASH_DEPRECATION_WARNINGS 1
#endif

#include "nvtess.h"

namespace BuildOptimizationThirdParty
{
	namespace NvTriStripHelper
	{
		/**
		* Provides skeletal mesh render data to the NVIDIA tessellation library.
		*/
		class FSkeletalMeshNvRenderBuffer : public nv::RenderBuffer
		{
		public:

			/** Construct from static mesh render buffers. */
			FSkeletalMeshNvRenderBuffer(
				const TArray<FSoftSkinVertex>& InVertexBuffer,
				const uint32 InTexCoordCount,
				const TArray<uint32>& Indices)
				: VertexBuffer(InVertexBuffer)
				, TexCoordCount(InTexCoordCount)
			{
				mIb = new nv::IndexBuffer((void*)Indices.GetData(), nv::IBT_U32, Indices.Num(), false);
			}

			/** Retrieve the position and first texture coordinate of the specified index. */
			virtual nv::Vertex getVertex(unsigned int Index) const override
			{
				nv::Vertex Vertex;

				check(Index < (unsigned int)VertexBuffer.Num());

				const FSoftSkinVertex& SrcVertex = VertexBuffer[Index];

				Vertex.pos.x = SrcVertex.Position.X;
				Vertex.pos.y = SrcVertex.Position.Y;
				Vertex.pos.z = SrcVertex.Position.Z;

				if (TexCoordCount > 0)
				{
					Vertex.uv.x = SrcVertex.UVs[0].X;
					Vertex.uv.y = SrcVertex.UVs[0].Y;
				}
				else
				{
					Vertex.uv.x = 0.0f;
					Vertex.uv.y = 0.0f;
				}

				return Vertex;
			}

		private:
			/** The vertex buffer for the skeletal mesh. */
			const TArray<FSoftSkinVertex>& VertexBuffer;
			const uint32 TexCoordCount;

			/** Copying is forbidden. */
			FSkeletalMeshNvRenderBuffer(const FSkeletalMeshNvRenderBuffer&);
			FSkeletalMeshNvRenderBuffer& operator=(const FSkeletalMeshNvRenderBuffer&);
		};

		/**
		* Provides static mesh render data to the NVIDIA tessellation library.
		*/
		class FStaticMeshNvRenderBuffer : public nv::RenderBuffer
		{
		public:

			/** Construct from static mesh render buffers. */
			FStaticMeshNvRenderBuffer(
				const FPositionVertexBuffer& InPositionVertexBuffer,
				const FStaticMeshVertexBuffer& InVertexBuffer,
				const TArray<uint32>& Indices);

			/** Retrieve the position and first texture coordinate of the specified index. */
			virtual nv::Vertex getVertex(unsigned int Index) const override;

		private:

			/** The position vertex buffer for the static mesh. */
			const FPositionVertexBuffer& PositionVertexBuffer;

			/** The vertex buffer for the static mesh. */
			const FStaticMeshVertexBuffer& VertexBuffer;

			/** Copying is forbidden. */
			FStaticMeshNvRenderBuffer(const FStaticMeshNvRenderBuffer&);
			FStaticMeshNvRenderBuffer& operator=(const FStaticMeshNvRenderBuffer&);
		};

		FStaticMeshNvRenderBuffer::FStaticMeshNvRenderBuffer(
			const FPositionVertexBuffer& InPositionVertexBuffer,
			const FStaticMeshVertexBuffer& InVertexBuffer,
			const TArray<uint32>& Indices)
			: PositionVertexBuffer(InPositionVertexBuffer)
			, VertexBuffer(InVertexBuffer)
		{
			check(PositionVertexBuffer.GetNumVertices() == VertexBuffer.GetNumVertices());
			mIb = new nv::IndexBuffer((void*)Indices.GetData(), nv::IBT_U32, Indices.Num(), false);
		}

		nv::Vertex FStaticMeshNvRenderBuffer::getVertex(unsigned int Index) const
		{
			nv::Vertex Vertex;

			check(Index < PositionVertexBuffer.GetNumVertices());

			const FVector3f& Position = PositionVertexBuffer.VertexPosition(Index);
			Vertex.pos.x = Position.X;
			Vertex.pos.y = Position.Y;
			Vertex.pos.z = Position.Z;

			if (VertexBuffer.GetNumTexCoords())
			{
				const FVector2f UV = VertexBuffer.GetVertexUV(Index, 0);
				Vertex.uv.x = UV.X;
				Vertex.uv.y = UV.Y;
			}
			else
			{
				Vertex.uv.x = 0.0f;
				Vertex.uv.y = 0.0f;
			}

			return Vertex;
		}

		void BuildStaticAdjacencyIndexBuffer(
			const FPositionVertexBuffer& PositionVertexBuffer,
			const FStaticMeshVertexBuffer& VertexBuffer,
			const TArray<uint32>& Indices,
			TArray<uint32>& OutPnAenIndices
		)
		{
			if (Indices.Num())
			{
				FStaticMeshNvRenderBuffer StaticMeshRenderBuffer(PositionVertexBuffer, VertexBuffer, Indices);
				nv::IndexBuffer* PnAENIndexBuffer = nv::tess::buildTessellationBuffer(&StaticMeshRenderBuffer, nv::DBM_PnAenDominantCorner, true);
				check(PnAENIndexBuffer);
				const int32 IndexCount = (int32)PnAENIndexBuffer->getLength();
				OutPnAenIndices.Empty(IndexCount);
				OutPnAenIndices.AddUninitialized(IndexCount);
				for (int32 Index = 0; Index < IndexCount; ++Index)
				{
					OutPnAenIndices[Index] = (*PnAENIndexBuffer)[Index];
				}
				delete PnAENIndexBuffer;
			}
			else
			{
				OutPnAenIndices.Empty();
			}
		}

		void BuildSkeletalAdjacencyIndexBuffer(
			const TArray<FSoftSkinVertex>& VertexBuffer,
			const uint32 TexCoordCount,
			const TArray<uint32>& Indices,
			TArray<uint32>& OutPnAenIndices
		)
		{
			if (Indices.Num())
			{
				FSkeletalMeshNvRenderBuffer SkeletalMeshRenderBuffer(VertexBuffer, TexCoordCount, Indices);
				nv::IndexBuffer* PnAENIndexBuffer = nv::tess::buildTessellationBuffer(&SkeletalMeshRenderBuffer, nv::DBM_PnAenDominantCorner, true);
				check(PnAENIndexBuffer);
				const int32 IndexCount = (int32)PnAENIndexBuffer->getLength();
				OutPnAenIndices.Empty(IndexCount);
				OutPnAenIndices.AddUninitialized(IndexCount);
				for (int32 Index = 0; Index < IndexCount; ++Index)
				{
					OutPnAenIndices[Index] = (*PnAENIndexBuffer)[Index];
				}
				delete PnAENIndexBuffer;
			}
			else
			{
				OutPnAenIndices.Empty();
			}
		}
	}
}
