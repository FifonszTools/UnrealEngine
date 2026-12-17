// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "RHI.h"
#include "RHIResourceUtils.h"
#include "RenderUtils.h"
#include "Misc/AutomationTest.h"
#include "Math/DoubleFloat.h"
#include "RenderUtils.h"
#include "RayTracing/RayTracingGeometryManager.h"

#if WITH_DEV_AUTOMATION_TESTS || WITH_EDITOR

// What a test needs on top of inline ray tracing, which every test requires.
// Ray tracing shaders aren't a requirement: tests also trace with ray generation shaders where they are available (see UE::RayTracingTestbed::GetTracePaths).
enum class ERayTracingTestbedRequirements : uint8
{
	None = 0,

	// Skipped on RHIs that don't support (or have disabled) acceleration structure compaction
	Compaction = 1 << 0,

	OpacityMicromaps = 1 << 1,

	// Compaction by FRayTracingGeometryManager (see FRayTracingGeometryManager::IsCompactionEnabled)
	ManagerCompaction = 1 << 2,
};
ENUM_CLASS_FLAGS(ERayTracingTestbedRequirements)

template<ERayTracingTestbedRequirements Requirements>
class TRayTracingTestbedBase : public FAutomationTestBase
{
public:
	TRayTracingTestbedBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

	virtual bool CanRunInEnvironment(const FString& TestParams, FString* OutReason, bool* OutWarn) const override
	{
		// CanUseInlineRayTracing also checks that ray tracing is enabled for the project, without which the inline test shaders aren't compiled
		if (!GRHIGlobals.RayTracing.Supported || !CanUseInlineRayTracing(GMaxRHIShaderPlatform))
		{
			return SkipTest(TEXT("RHI does not support Ray Tracing and/or Inline Ray Tracing."), OutReason, OutWarn);
		}

		if (EnumHasAnyFlags(Requirements, ERayTracingTestbedRequirements::Compaction) && !GRHIGlobals.RayTracing.SupportsAccelerationStructureCompaction)
		{
			return SkipTest(TEXT("RHI does not support acceleration structure compaction."), OutReason, OutWarn);
		}

		if (EnumHasAnyFlags(Requirements, ERayTracingTestbedRequirements::OpacityMicromaps) && !AreOpacityMicromapsEnabled())
		{
			return SkipTest(TEXT("Opacity micromaps are not enabled. They require a DXR 1.2 device and r.RayTracing.OpacityMicromaps.ProjectEnabled=1."), OutReason, OutWarn);
		}

#if RHI_RAYTRACING
		if (EnumHasAnyFlags(Requirements, ERayTracingTestbedRequirements::ManagerCompaction) && (!FRayTracingGeometryManager::IsCompactionEnabled() || !IsRayTracingEnabled()))
		{
			return SkipTest(TEXT("Requires ray tracing to be enabled and compaction by the Ray Tracing Geometry Manager (not available in commandlets)."), OutReason, OutWarn);
		}
#endif // RHI_RAYTRACING

		return true;
	}

private:
	static bool SkipTest(const TCHAR* Reason, FString* OutReason, bool* OutWarn)
	{
		if (OutReason)
		{
			*OutReason = Reason;
		}

		if (OutWarn)
		{
			*OutWarn = false;
		}

		return false;
	}
};

using FRayTracingTestbedBase = TRayTracingTestbedBase<ERayTracingTestbedRequirements::None>;
using FRayTracingCompactionTestbedBase = TRayTracingTestbedBase<ERayTracingTestbedRequirements::Compaction>;
using FRayTracingOpacityMicromapTestbedBase = TRayTracingTestbedBase<ERayTracingTestbedRequirements::OpacityMicromaps>;
using FRayTracingManagerCompactionTestbedBase = TRayTracingTestbedBase<ERayTracingTestbedRequirements::Compaction | ERayTracingTestbedRequirements::ManagerCompaction>;

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingTestbed, FRayTracingTestbedBase, "System.Renderer.RayTracing.BasicRayTracing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingCopyAccelerationStructureCloneTest, FRayTracingTestbedBase, "System.Renderer.RayTracing.CopyAccelerationStructure.Clone", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingCopyAccelerationStructureCloneAndUpdateTest, FRayTracingTestbedBase, "System.Renderer.RayTracing.CopyAccelerationStructure.CloneAndUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingUpdateFromSourceGeometryTest, FRayTracingTestbedBase, "System.Renderer.RayTracing.UpdateFromSourceGeometry", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingOpacityMicromapTest, FRayTracingOpacityMicromapTestbedBase, "System.Renderer.RayTracing.OpacityMicromaps", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingCopyAccelerationStructureCompactTest, FRayTracingCompactionTestbedBase, "System.Renderer.RayTracing.CopyAccelerationStructure.Compact", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingCopyAccelerationStructureCompactPersistentSBTTest, FRayTracingCompactionTestbedBase, "System.Renderer.RayTracing.CopyAccelerationStructure.CompactPersistentSBT", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRayTracingCompactionManagerFlowTest, FRayTracingManagerCompactionTestbedBase, "System.Renderer.RayTracing.Compaction.ManagerFlow", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

#if RHI_RAYTRACING

#include "RayTracingGeometryInstance.h"
#include "RayTracing/RayTracingBasicShaders.h"
#include "RayTracingInstanceBufferUtil.h"
#include "RayTracingDefinitions.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RayTracingPayloadType.h"
#include "GlobalShader.h"
#include "Containers/DynamicRHIResourceArray.h"
#include "Containers/StaticArray.h"
#include "RenderUtils.h"
#include "RHIUtilities.h"
#include "RHIResourceReplace.h"
#include "RHIGPUReadback.h"
#include "RHIRayTracing.h"
#include "DynamicRHI.h"
#include "RayTracingGeometry.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "OpacityMicromapCurve.h"
#include "ShaderCompilerCore.h"
#include "ShaderParameterStruct.h"
#include "ShaderPlatformConfig.h"
#include "Misc/ScopeExit.h"

BEGIN_SHADER_PARAMETER_STRUCT(FRayTracingTestbedBuildTLASPassParams, )
	RDG_BUFFER_ACCESS(InstanceBuffer, ERHIAccess::SRVCompute)
	RDG_BUFFER_ACCESS(HitGroupContributionsBuffer, ERHIAccess::SRVCompute)
END_SHADER_PARAMETER_STRUCT()

// Shared by the inline ray tracing test shaders
namespace UE::RayTracingTestbed
{
	// One wave32 per thread group, like the other inline ray tracing shaders that don't use wave64.
	static constexpr uint32 InlineThreadGroupSizeX = 32;

	static bool ShouldCompileInlineShader(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsRayTracingEnabledForProject(Parameters.Platform);
	}

	static void ModifyInlineShaderCompilationEnvironment(FShaderCompilerEnvironment& OutEnvironment)
	{
		OutEnvironment.CompilerFlags.Add(CFLAG_Wave32);
		OutEnvironment.CompilerFlags.Add(CFLAG_InlineRayTracing);

		OutEnvironment.SetDefine(TEXT("INLINE_RAY_TRACING_THREAD_GROUP_SIZE_X"), InlineThreadGroupSizeX);
	}
} // namespace UE::RayTracingTestbed

// Traces the test rays with inline ray tracing, writing the same occlusion results as FBasicOcclusionMainRGS.
class FRayTracingTestbedInlineOcclusionCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRayTracingTestbedInlineOcclusionCS)
	SHADER_USE_PARAMETER_STRUCT(FRayTracingTestbedInlineOcclusionCS, FGlobalShader)

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_SRV(RaytracingAccelerationStructure, TLAS)
		SHADER_PARAMETER_SRV(StructuredBuffer<FBasicRayData>, Rays)
		SHADER_PARAMETER_UAV(RWStructuredBuffer<uint>, OcclusionOutput)
		SHADER_PARAMETER(uint32, NumRays)
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		UE::RayTracingTestbed::ModifyInlineShaderCompilationEnvironment(OutEnvironment);
	}

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return UE::RayTracingTestbed::ShouldCompileInlineShader(Parameters);
	}
};
IMPLEMENT_GLOBAL_SHADER(FRayTracingTestbedInlineOcclusionCS, "/Engine/Private/RayTracing/RayTracingTestbedInline.usf", "TestInlineOcclusionMainCS", SF_Compute);

// Traces the test rays with inline ray tracing, writing the same intersection results as FBasicIntersectionMainRGS.
class FRayTracingTestbedInlineIntersectionCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRayTracingTestbedInlineIntersectionCS)
	SHADER_USE_PARAMETER_STRUCT(FRayTracingTestbedInlineIntersectionCS, FGlobalShader)

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_SRV(RaytracingAccelerationStructure, TLAS)
		SHADER_PARAMETER_SRV(StructuredBuffer<FBasicRayData>, Rays)
		SHADER_PARAMETER_UAV(RWStructuredBuffer<FIntersectionPayload>, IntersectionOutput)
		SHADER_PARAMETER(uint32, NumRays)
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		UE::RayTracingTestbed::ModifyInlineShaderCompilationEnvironment(OutEnvironment);
	}

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return UE::RayTracingTestbed::ShouldCompileInlineShader(Parameters);
	}
};
IMPLEMENT_GLOBAL_SHADER(FRayTracingTestbedInlineIntersectionCS, "/Engine/Private/RayTracing/RayTracingTestbedInline.usf", "TestInlineIntersectionMainCS", SF_Compute);

// FBasicIntersectionMainCHS that also checks the hit triangle against the vertex and index buffers its hit group record references
class FRayTracingTestbedVertexFetchCHS : public FBuiltInRayTracingShader
{
	DECLARE_GLOBAL_SHADER(FRayTracingTestbedVertexFetchCHS);
public:

	FRayTracingTestbedVertexFetchCHS() = default;
	FRayTracingTestbedVertexFetchCHS(const ShaderMetaType::CompiledShaderInitializerType& Initializer)
		: FBuiltInRayTracingShader(Initializer)
	{}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FBuiltInRayTracingShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);

		OutEnvironment.SetDefine(TEXT("VERTEX_FETCH_MISMATCH_PRIMITIVE_INDEX"), MismatchPrimitiveIndex);
		OutEnvironment.SetDefine(TEXT("VERTEX_FETCH_TOLERANCE"), 1.0e-3f);
	}

	static ERayTracingPayloadType GetRayTracingPayloadType(const int32 PermutationId)
	{
		return ERayTracingPayloadType::Default;
	}

	// Written as the primitive index of a hit whose triangle, loaded through the hit group record, doesn't contain the hit point.
	// Fits a signed int so that the HLSL define stays a plain literal.
	static constexpr uint32 MismatchPrimitiveIndex = 0x7FFFFFFE;
};
IMPLEMENT_GLOBAL_SHADER(FRayTracingTestbedVertexFetchCHS, "/Engine/Private/RayTracing/RayTracingTestbedHitGroup.usf", "TestVertexFetchMainCHS", SF_RayHitGroup);

namespace UE::RayTracingTestbed
{
	static constexpr uint32 NumRays = 4;

	// Number of quads per side of the grid geometries. The grids give compaction something to shrink, unlike the single triangle.
	static constexpr uint32 GridQuadsPerSide = 32;

	struct FResources
	{
		FBufferRHIRef TriangleVertexBuffer;
		FBufferRHIRef TriangleIndexBuffer;

		FBufferRHIRef GridVertexBuffer;
		FBufferRHIRef ShiftedGridVertexBuffer;
		FBufferRHIRef GridIndexBuffer;
		uint32 NumGridVertices = 0;
		uint32 NumGridTriangles = 0;

		FBufferRHIRef RayBuffer;
		FShaderResourceViewRHIRef RayBufferView;
	};

	enum class EGeometryShape
	{
		// Single triangle (1,-1,0) (1,1,0) (-1,-1,0)
		Triangle,

		// Grid of GridQuadsPerSide x GridQuadsPerSide quads covering x in [0, 1], y in [-1, 1], z = 0
		Grid,

		// Grid with the same topology shifted to cover x in [-1, 0], so the expected hits and misses are swapped on the ray x coordinate
		ShiftedGrid,
	};

	// D3D12_RAYTRACING_OPACITY_MICROMAP_STATE, which is also the 2-bit code of a micro-triangle in a 4-state micromap. 2-state micromaps keep the low bit.
	enum class EOpacityMicromapState : uint8
	{
		Transparent = 0,
		Opaque = 1,
		UnknownTransparent = 2,
		UnknownOpaque = 3,
	};

	// Special indices (D3D12_RAYTRACING_OPACITY_MICROMAP_SPECIAL_INDEX) classify a whole triangle without a micromap array: -1 is transparent, -2 opaque and so on.
	static uint32 GetOpacityMicromapSpecialIndex(EOpacityMicromapState State)
	{
		return static_cast<uint32>(-(int32(State) + 1));
	}

	static FResources CreateResources(FRHICommandListImmediate& RHICmdList)
	{
		FResources Resources;

		{
			const FVector3f PositionData[] =
			{
				FVector3f( 1, -1, 0),
				FVector3f( 1,  1, 0),
				FVector3f(-1, -1, 0),
			};

			Resources.TriangleVertexBuffer = UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedVB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(PositionData));
		}

		{
			const uint16 IndexData[] =
			{
				0, 1, 2
			};

			Resources.TriangleIndexBuffer = UE::RHIResourceUtils::CreateIndexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedIB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(IndexData));
		}

		{
			const uint32 NumVerticesPerSide = GridQuadsPerSide + 1;

			TArray<FVector3f> GridPositions;
			GridPositions.Reserve(NumVerticesPerSide * NumVerticesPerSide);

			for (uint32 Y = 0; Y < NumVerticesPerSide; ++Y)
			{
				for (uint32 X = 0; X < NumVerticesPerSide; ++X)
				{
					const float PositionX = float(X) / float(GridQuadsPerSide);
					const float PositionY = -1.0f + 2.0f * float(Y) / float(GridQuadsPerSide);
					GridPositions.Add(FVector3f(PositionX, PositionY, 0.0f));
				}
			}

			TArray<FVector3f> ShiftedGridPositions;
			ShiftedGridPositions.Reserve(GridPositions.Num());

			for (const FVector3f& Position : GridPositions)
			{
				ShiftedGridPositions.Add(Position - FVector3f(1.0f, 0.0f, 0.0f));
			}

			TArray<uint16> GridIndices;
			GridIndices.Reserve(GridQuadsPerSide * GridQuadsPerSide * 6);

			for (uint32 Y = 0; Y < GridQuadsPerSide; ++Y)
			{
				for (uint32 X = 0; X < GridQuadsPerSide; ++X)
				{
					const uint16 Corner00 = uint16(Y * NumVerticesPerSide + X);
					const uint16 Corner10 = uint16(Corner00 + 1);
					const uint16 Corner01 = uint16(Corner00 + NumVerticesPerSide);
					const uint16 Corner11 = uint16(Corner01 + 1);

					GridIndices.Append({ Corner00, Corner10, Corner11 });
					GridIndices.Append({ Corner00, Corner11, Corner01 });
				}
			}

			Resources.NumGridVertices = GridPositions.Num();
			Resources.NumGridTriangles = GridIndices.Num() / 3;

			Resources.GridVertexBuffer = UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedGridVB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(GridPositions));
			Resources.ShiftedGridVertexBuffer = UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedShiftedGridVB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(ShiftedGridPositions));
			Resources.GridIndexBuffer = UE::RHIResourceUtils::CreateIndexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedGridIB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(GridIndices));
		}

		{
			// Expected results are the same for the triangle and the grid: the grid covers the triangle's hit points but not the miss point of ray 3.
			// The shifted grid only covers the point of ray 3 (see GetExpectedRayHits).
			const FBasicRayTracingRay RayData[] =
			{
				FBasicRayTracingRay{ { 0.75f, 0.0f, -1.0f}, 0xFFFFFFFF, {0.0f, 0.0f,  1.0f}, 100000.0f }, // expected to hit
				FBasicRayTracingRay{ { 0.75f, 0.0f, -1.0f}, 0xFFFFFFFF, {0.0f, 0.0f,  1.0f},      0.5f }, // expected to miss (short ray)
				FBasicRayTracingRay{ { 0.75f, 0.0f,  1.0f}, 0xFFFFFFFF, {0.0f, 0.0f, -1.0f}, 100000.0f }, // expected to hit  (should hit back face)
				FBasicRayTracingRay{ {-0.75f, 0.0f, -1.0f}, 0xFFFFFFFF, {0.0f, 0.0f,  1.0f}, 100000.0f }, // expected to miss (doesn't intersect)
			};

			Resources.RayBuffer = UE::RHIResourceUtils::CreateBufferFromArray(
				RHICmdList,
				TEXT("RayBuffer"),
				BUF_Static | BUF_ShaderResource | BUF_StructuredBuffer,
				ERHIAccess::SRVMask,
				MakeConstArrayView(RayData)
			);

			Resources.RayBufferView = RHICmdList.CreateShaderResourceView(Resources.RayBuffer,
				FRHIViewDesc::CreateBufferSRV()
				.SetType(FRHIViewDesc::EBufferType::Structured)
				.SetStride(sizeof(FBasicRayTracingRay))
				.SetNumElements(NumRays)
			);
		}

		return Resources;
	}

	static FRayTracingGeometryInitializer CreateGeometryInitializer(const FResources& Resources, EGeometryShape Shape, bool bAllowUpdate = false)
	{
		const bool bGrid = Shape != EGeometryShape::Triangle;

		FRayTracingGeometryInitializer GeometryInitializer;
		GeometryInitializer.DebugName = Shape == EGeometryShape::Grid ? FName("DebugGrid") : Shape == EGeometryShape::ShiftedGrid ? FName("DebugShiftedGrid") : FName("DebugTriangle");
		GeometryInitializer.IndexBuffer = bGrid ? Resources.GridIndexBuffer : Resources.TriangleIndexBuffer;
		GeometryInitializer.IndexBufferStride = sizeof(uint16);
		GeometryInitializer.GeometryType = RTGT_Triangles;
		GeometryInitializer.bFastBuild = false;
		GeometryInitializer.bAllowUpdate = bAllowUpdate;

		FRayTracingGeometrySegment Segment;
		Segment.VertexBuffer = Shape == EGeometryShape::Grid ? Resources.GridVertexBuffer : Shape == EGeometryShape::ShiftedGrid ? Resources.ShiftedGridVertexBuffer : Resources.TriangleVertexBuffer;
		Segment.NumPrimitives = bGrid ? Resources.NumGridTriangles : 1;
		Segment.MaxVertices = bGrid ? Resources.NumGridVertices : 3;
		GeometryInitializer.Segments.Add(Segment);
		GeometryInitializer.TotalPrimitiveCount = Segment.NumPrimitives;

		return GeometryInitializer;
	}

	// Builds or updates Geometry. When CompactedSizeOutputBuffer is set, the compacted size is written to its first 8 bytes.
	static void BuildGeometry(FRHICommandListImmediate& RHICmdList, FRHIRayTracingGeometry* Geometry, EAccelerationStructureBuildMode BuildMode, FRHIBuffer* CompactedSizeOutputBuffer = nullptr)
	{
		FRayTracingGeometryBuildParams GeometryBuildParams;
		GeometryBuildParams.Geometry = Geometry;
		GeometryBuildParams.BuildMode = BuildMode;
		GeometryBuildParams.CompactedSizeOutputBuffer = CompactedSizeOutputBuffer;
		GeometryBuildParams.CompactedSizeOutputOffset = 0;

		const FRayTracingAccelerationStructureSize SizeInfo = Geometry->GetSizeInfo();
		const uint64 GeometryScratchSize = BuildMode == EAccelerationStructureBuildMode::Update ? SizeInfo.UpdateScratchSize : SizeInfo.BuildScratchSize;
		::RayTracing::BuildAccelerationStructures(RHICmdList, MakeConstArrayView(&GeometryBuildParams, 1), MakeConstArrayView(&GeometryScratchSize, 1));

		// #yuriy_todo: explicit transitions and state validation for BLAS
		// RHICmdList.Transition(FRHITransitionInfo(Geometry, ERHIAccess::BVHWrite, ERHIAccess::BVHRead));
	}

	// Out-of-place update: Geometry receives the acceleration structure of SourceGeometry refitted to Geometry's vertices (see FRayTracingGeometryBuildParams::SourceGeometry).
	// When Segments isn't empty, it replaces the vertex buffers of Geometry first.
	static void UpdateGeometryFromSource(FRHICommandListImmediate& RHICmdList, FRHIRayTracingGeometry* Geometry, FRHIRayTracingGeometry* SourceGeometry, TConstArrayView<FRayTracingGeometrySegment> Segments = {})
	{
		FRayTracingGeometryBuildParams GeometryBuildParams;
		GeometryBuildParams.Geometry = Geometry;
		GeometryBuildParams.BuildMode = EAccelerationStructureBuildMode::Update;
		GeometryBuildParams.SourceGeometry = SourceGeometry;
		GeometryBuildParams.Segments = Segments;

		const uint64 GeometryScratchSize = Geometry->GetSizeInfo().UpdateScratchSize;
		::RayTracing::BuildAccelerationStructures(RHICmdList, MakeConstArrayView(&GeometryBuildParams, 1), MakeConstArrayView(&GeometryScratchSize, 1));
	}

	// Fully builds all Params in a single RHIBuildAccelerationStructures call (RayTracing::BuildAccelerationStructures may split them into batches)
	static void BuildGeometriesInSingleCall(FRHICommandListImmediate& RHICmdList, TConstArrayView<FRayTracingGeometryBuildParams> Params)
	{
		const uint64 ScratchAlignment = FMath::Max<uint64>(GRHIGlobals.RayTracing.ScratchBufferAlignment, 1);

		uint64 ScratchSize = 0;
		for (const FRayTracingGeometryBuildParams& P : Params)
		{
			check(P.BuildMode == EAccelerationStructureBuildMode::Build);
			ScratchSize += Align(P.Geometry->GetSizeInfo().BuildScratchSize, ScratchAlignment);
		}

		const FRHIBufferCreateDesc CreateDesc =
			FRHIBufferCreateDesc::Create(TEXT("RayTracingTestbedScratch"), ScratchSize, 0, EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::RayTracingScratch)
			.SetInitialState(ERHIAccess::UAVCompute);
		const FBufferRHIRef ScratchBuffer = RHICmdList.CreateBuffer(CreateDesc);

		FRHIBufferRange ScratchBufferRange{};
		ScratchBufferRange.Buffer = ScratchBuffer;
		RHICmdList.BuildAccelerationStructures(Params, ScratchBufferRange);
	}

	// Creates and builds a BLAS. When CompactedSizeOutputBuffer is set, the compacted size is written to its first 8 bytes.
	static FRayTracingGeometryRHIRef CreateAndBuildGeometry(FRHICommandListImmediate& RHICmdList, const FResources& Resources, EGeometryShape Shape, FRHIBuffer* CompactedSizeOutputBuffer = nullptr, bool bAllowUpdate = false)
	{
		FRayTracingGeometryRHIRef Geometry = RHICmdList.CreateRayTracingGeometry(CreateGeometryInitializer(Resources, Shape, bAllowUpdate));

		BuildGeometry(RHICmdList, Geometry, EAccelerationStructureBuildMode::Build, CompactedSizeOutputBuffer);

		return Geometry;
	}

	using FExpectedRayHits = TStaticArray<bool, NumRays>;

	static FExpectedRayHits GetExpectedRayHits(EGeometryShape Shape)
	{
		FExpectedRayHits bExpectedHits;

		const bool bShifted = Shape == EGeometryShape::ShiftedGrid;
		bExpectedHits[0] = !bShifted;
		bExpectedHits[1] = false;
		bExpectedHits[2] = !bShifted;
		bExpectedHits[3] = bShifted;

		return bExpectedHits;
	}

	struct FTestScene
	{
		FRayTracingSceneRHIRef SceneRHI;
		FBufferRHIRef SceneBuffer;
		FBufferRHIRef ScratchBuffer;
		FShaderResourceViewRHIRef SceneView;
	};

	template<typename ResultType>
	static FBufferRHIRef CreateResultBuffer(FRHICommandListImmediate& RHICmdList, const TCHAR* Name, uint32 NumResults, FUnorderedAccessViewRHIRef& OutResultBufferView)
	{
		const FRHIBufferCreateDesc CreateDesc =
			FRHIBufferCreateDesc::CreateStructured<ResultType>(Name, NumResults)
			.AddUsage(EBufferUsageFlags::Static | EBufferUsageFlags::UnorderedAccess)
			.SetInitialState(ERHIAccess::UAVMask);

		FBufferRHIRef ResultBuffer = RHICmdList.CreateBuffer(CreateDesc);
		OutResultBufferView = RHICmdList.CreateUnorderedAccessView(ResultBuffer,
			FRHIViewDesc::CreateBufferUAV()
			.SetType(FRHIViewDesc::EBufferType::Structured)
			.SetStride(sizeof(ResultType))
			.SetNumElements(NumResults)
		);

		return ResultBuffer;
	}

	static TArray<bool> ReadOcclusionResults(FRHICommandListImmediate& RHICmdList, FRHIBuffer* OcclusionResultBuffer, uint32 NumResults)
	{
		const uint32* MappedResults = (const uint32*)RHICmdList.LockBuffer(OcclusionResultBuffer, 0, sizeof(uint32) * NumResults, RLM_ReadOnly);
		check(MappedResults);

		TArray<bool> bHits;
		bHits.SetNumUninitialized(NumResults);

		for (uint32 RayIndex = 0; RayIndex < NumResults; ++RayIndex)
		{
			bHits[RayIndex] = MappedResults[RayIndex] != 0;
		}

		RHICmdList.UnlockBuffer(OcclusionResultBuffer);

		return bHits;
	}

	// Builds a TLAS with a single instance of Geometry.
	static FTestScene CreateAndBuildScene(FRHICommandListImmediate& RHICmdList, FRHIRayTracingGeometry* Geometry, ERayTracingInstanceFlags InstanceFlags)
	{
		static constexpr uint32 NumTransforms = 1;
		static constexpr uint32 NumInstances = 1;

		FRayTracingGeometryInstance Instances[NumInstances] = {};
		Instances[0].GeometryRHI = Geometry;
		Instances[0].NumTransforms = NumTransforms;
		Instances[0].Transforms = MakeArrayView(&FMatrix::Identity, 1);
		Instances[0].InstanceContributionToHitGroupIndex = 0;
		Instances[0].Flags = InstanceFlags;

		FRayTracingInstanceBufferBuilder RayTracingInstanceBufferBuilder;
		RayTracingInstanceBufferBuilder.Init(Instances, FVector::ZeroVector);

		FRayTracingSceneRHIRef RayTracingSceneRHI;
		{
			FRayTracingSceneInitializer Initializer;
			Initializer.DebugName = FName("FRayTracingScene");
			Initializer.MaxNumInstances = RayTracingInstanceBufferBuilder.GetMaxNumInstances();
			Initializer.BuildFlags = ERayTracingAccelerationStructureFlags::FastTrace;

			RayTracingSceneRHI = RHICreateRayTracingScene(MoveTemp(Initializer));
		}

		const FRayTracingSceneInitializer& SceneInitializer = RayTracingSceneRHI->GetInitializer();

		FRayTracingAccelerationStructureSize SceneSizeInfo = RHICalcRayTracingSceneSize(SceneInitializer);

		const FRHIBufferCreateDesc SceneBufferCreateDesc =
			FRHIBufferCreateDesc::Create(TEXT("RayTracingTestBedSceneBuffer"), uint32(SceneSizeInfo.ResultSize), 0, EBufferUsageFlags::AccelerationStructure)
			.SetInitialState(ERHIAccess::BVHWrite);
		FBufferRHIRef SceneBuffer = RHICmdList.CreateBuffer(SceneBufferCreateDesc);

		const FRHIBufferCreateDesc ScratchBufferCreateDesc =
			FRHIBufferCreateDesc::Create(TEXT("RayTracingTestBedScratchBuffer"), uint32(SceneSizeInfo.BuildScratchSize), 0, EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::RayTracingScratch)
			.SetInitialState(ERHIAccess::UAVCompute);
		FBufferRHIRef ScratchBuffer = RHICmdList.CreateBuffer(ScratchBufferCreateDesc);

		{
			FRDGBuilder GraphBuilder(RHICmdList);

			FRDGBufferRef InstanceBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(GRHIGlobals.RayTracing.InstanceDescriptorSize, SceneInitializer.MaxNumInstances), TEXT("RayTracingTestBedInstanceBuffer"));

			FRDGBufferRef HitGroupContributionsBuffer = nullptr;

			if (GRHIGlobals.RayTracing.RequiresSeparateHitGroupContributionsBuffer)
			{
				HitGroupContributionsBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, SceneInitializer.MaxNumInstances), TEXT("RayTracingTestBedHitGroupBuffer"));
			}

			RayTracingInstanceBufferBuilder.FillRayTracingInstanceUploadBuffer(GraphBuilder);
			RayTracingInstanceBufferBuilder.FillAccelerationStructureAddressesBuffer(GraphBuilder);

			FRayTracingInstanceBufferBuildParams InstanceBufferBuildParams;
			InstanceBufferBuildParams.InstancesUAV = GraphBuilder.CreateUAV(InstanceBuffer);
			InstanceBufferBuildParams.HitGroupContributionsUAV = HitGroupContributionsBuffer ? GraphBuilder.CreateUAV(HitGroupContributionsBuffer) : nullptr;
			InstanceBufferBuildParams.MaxNumInstances = SceneInitializer.MaxNumInstances;

			RayTracingInstanceBufferBuilder.BuildRayTracingInstanceBuffer(GraphBuilder, InstanceBufferBuildParams);

			FRayTracingTestbedBuildTLASPassParams* BuildTLASPassParams = GraphBuilder.AllocParameters<FRayTracingTestbedBuildTLASPassParams>();
			BuildTLASPassParams->InstanceBuffer = InstanceBuffer;
			BuildTLASPassParams->HitGroupContributionsBuffer = HitGroupContributionsBuffer;

			TArray<FRHIRayTracingGeometry*, SceneRenderingAllocator>& ReferencedGeometries = GraphBuilder.AllocArray<FRHIRayTracingGeometry*>();
			ReferencedGeometries.Append(RayTracingInstanceBufferBuilder.GetReferencedGeometries());
			const uint32 NumSceneInstances = RayTracingInstanceBufferBuilder.GetMaxNumInstances();

			GraphBuilder.AddPass(
				RDG_EVENT_NAME("RayTracingTestbed::BuildScene"),
				BuildTLASPassParams,
				ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[
					RayTracingSceneRHI,
					SceneBuffer,
					ScratchBuffer,
					InstanceBuffer,
					HitGroupContributionsBuffer,
					bRequiresSeparateHitGroupContributionsBuffer = GRHIGlobals.RayTracing.RequiresSeparateHitGroupContributionsBuffer,
					&ReferencedGeometries,
					NumSceneInstances](FRDGAsyncTask, FRHICommandList& RHICmdList)
				{
					FRayTracingSceneBuildParams BuildParams;
					BuildParams.Scene = RayTracingSceneRHI;
					BuildParams.ScratchBuffer = ScratchBuffer;
					BuildParams.ScratchBufferOffset = 0;
					BuildParams.InstanceBuffer = InstanceBuffer->GetRHI();
					BuildParams.InstanceBufferOffset = 0;

					if (bRequiresSeparateHitGroupContributionsBuffer)
					{
						BuildParams.HitGroupContributionsBuffer = HitGroupContributionsBuffer->GetRHI();
						BuildParams.HitGroupContributionsBufferOffset = 0;
					}

					BuildParams.ReferencedGeometries = ReferencedGeometries;
					BuildParams.NumInstances = NumSceneInstances;

					RHICmdList.BindAccelerationStructureMemory(RayTracingSceneRHI, SceneBuffer, 0);
					RHICmdList.BuildAccelerationStructure(BuildParams);
				});

			GraphBuilder.Execute();
		}

		RHICmdList.Transition(FRHITransitionInfo(RayTracingSceneRHI.GetReference(), ERHIAccess::BVHWrite, ERHIAccess::BVHRead));

		// Inline ray tracing reads the TLAS through a shader resource view of its buffer, which is tracked separately from the scene.
		RHICmdList.Transition(FRHITransitionInfo(SceneBuffer, ERHIAccess::BVHWrite, ERHIAccess::BVHRead | ERHIAccess::SRVMask));

		FShaderResourceViewInitializer RayTracingSceneViewInitializer(SceneBuffer, RayTracingSceneRHI, 0);

		FTestScene Scene;
		Scene.SceneRHI = RayTracingSceneRHI;
		Scene.SceneBuffer = SceneBuffer;
		Scene.ScratchBuffer = ScratchBuffer;
		Scene.SceneView = RHICmdList.CreateShaderResourceView(RayTracingSceneViewInitializer);

		return Scene;
	}

	enum class ETracePath : uint8
	{
		RayGen,
		Inline,
	};

	static const TCHAR* GetTracePathName(ETracePath TracePath)
	{
		return TracePath == ETracePath::RayGen ? TEXT("RayGen") : TEXT("Inline");
	}

	// Every test requires inline ray tracing, the ray generation shader path is only tested where the RHI and the project support it.
	static TArray<ETracePath, TInlineAllocator<2>> GetTracePaths()
	{
		TArray<ETracePath, TInlineAllocator<2>> TracePaths;
		if (CanUseRayTracingShaders(GMaxRHIShaderPlatform))
		{
			TracePaths.Add(ETracePath::RayGen);
		}
		TracePaths.Add(ETracePath::Inline);
		return TracePaths;
	}

	// Inline ray tracing counterpart of DispatchBasicOcclusionRays.
	static void DispatchInlineOcclusionRays(FRHICommandListImmediate& RHICmdList, FRHIShaderResourceView* SceneView, FRHIShaderResourceView* RayBufferView, FRHIUnorderedAccessView* ResultView, uint32 NumTracedRays)
	{
		FRayTracingTestbedInlineOcclusionCS::FParameters Parameters;
		Parameters.TLAS = SceneView;
		Parameters.Rays = RayBufferView;
		Parameters.OcclusionOutput = ResultView;
		Parameters.NumRays = NumTracedRays;

		TShaderMapRef<FRayTracingTestbedInlineOcclusionCS> ComputeShader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
		const FIntVector GroupCount(FMath::DivideAndRoundUp(NumTracedRays, InlineThreadGroupSizeX), 1, 1);
		FComputeShaderUtils::Dispatch(RHICmdList, ComputeShader, Parameters, GroupCount);
	}

	// Inline ray tracing counterpart of DispatchBasicIntersectionRays.
	static void DispatchInlineIntersectionRays(FRHICommandListImmediate& RHICmdList, FRHIShaderResourceView* SceneView, FRHIShaderResourceView* RayBufferView, FRHIUnorderedAccessView* ResultView, uint32 NumTracedRays)
	{
		FRayTracingTestbedInlineIntersectionCS::FParameters Parameters;
		Parameters.TLAS = SceneView;
		Parameters.Rays = RayBufferView;
		Parameters.IntersectionOutput = ResultView;
		Parameters.NumRays = NumTracedRays;

		TShaderMapRef<FRayTracingTestbedInlineIntersectionCS> ComputeShader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
		const FIntVector GroupCount(FMath::DivideAndRoundUp(NumTracedRays, InlineThreadGroupSizeX), 1, 1);
		FComputeShaderUtils::Dispatch(RHICmdList, ComputeShader, Parameters, GroupCount);
	}

	// Similar to GetBasicRayTracingPipeline(...) but with a persistent shader binding table, whose hit group record is bound to a geometry.
	// The hit shader reads the vertex and index buffers through the record, so tracing also checks that the record references the geometry's.
	static FBasicRayTracingPipeline CreatePersistentSBTPipeline(FRHICommandListImmediate& RHICmdList, EShaderPlatform ShaderPlatform, FRHIRayTracingGeometry* Geometry)
	{
		FBasicRayTracingPipelineOptions Options;
		Options.ClosestHitShader = GetGlobalShaderMap(ShaderPlatform)->GetShader<FRayTracingTestbedVertexFetchCHS>().GetRayTracingShader();
		Options.SBTLifetime = ERayTracingShaderBindingTableLifetime::Persistent;
		Options.HitGroupIndexingMode = ERayTracingHitGroupIndexingMode::Allow;

		const FBasicRayTracingPipeline Pipeline = GetBasicRayTracingPipeline(RHICmdList, ShaderPlatform, Options);

		// The single instance of the test scene uses record 0: shader slot 0 of segment 0
		FRayTracingLocalShaderBindings HitGroupBinding;
		HitGroupBinding.BindingType = ERayTracingLocalShaderBindingType::Persistent;
		HitGroupBinding.Geometry = Geometry;
		HitGroupBinding.SegmentIndex = 0;
		HitGroupBinding.RecordIndex = 0;
		HitGroupBinding.ShaderIndexInPipeline = 0;
		RHICmdList.SetBindingsOnShaderBindingTable(Pipeline.SBT, Pipeline.PipelineState, 1, &HitGroupBinding, ERayTracingBindingType::HitGroup);

		RHICmdList.SetRayTracingMissShader(Pipeline.SBT, 0, Pipeline.PipelineState, 0, 0, nullptr, 0);
		RHICmdList.CommitShaderBindingTable(Pipeline.SBT);

		return Pipeline;
	}

	// Pipeline: traces through it, with the shader binding table the caller set up and committed, instead of the basic dispatches' own pipeline. TracePath must be RayGen.
	static bool TraceAndValidatePath(
		FRHICommandListImmediate& RHICmdList,
		const FResources& Resources,
		const FTestScene& Scene,
		FRHIRayTracingGeometry* Geometry,
		EGeometryShape Shape,
		ETracePath TracePath,
		TArray<FString>& OutErrors,
		const FBasicRayTracingPipeline* Pipeline = nullptr)
	{
		check(!Pipeline || TracePath == ETracePath::RayGen);

		FUnorderedAccessViewRHIRef OcclusionResultBufferView;
		FBufferRHIRef OcclusionResultBuffer = CreateResultBuffer<uint32>(RHICmdList, TEXT("OcclusionResultBuffer"), NumRays, OcclusionResultBufferView);

		FUnorderedAccessViewRHIRef IntersectionResultBufferView;
		FBufferRHIRef IntersectionResultBuffer = CreateResultBuffer<FBasicRayTracingIntersectionResult>(RHICmdList, TEXT("IntersectionResultBuffer"), NumRays, IntersectionResultBufferView);

		if (Pipeline)
		{
			DispatchBasicOcclusionRays(RHICmdList, *Pipeline, Scene.SceneView, Resources.RayBufferView, OcclusionResultBufferView, NumRays);
			DispatchBasicIntersectionRays(RHICmdList, *Pipeline, Scene.SceneView, Resources.RayBufferView, IntersectionResultBufferView, NumRays);
		}
		else if (TracePath == ETracePath::RayGen)
		{
			DispatchBasicOcclusionRays(RHICmdList, Scene.SceneView, Geometry, Resources.RayBufferView, OcclusionResultBufferView, NumRays);
			DispatchBasicIntersectionRays(RHICmdList, Scene.SceneView, Geometry, Resources.RayBufferView, IntersectionResultBufferView, NumRays);
		}
		else
		{
			DispatchInlineOcclusionRays(RHICmdList, Scene.SceneView, Resources.RayBufferView, OcclusionResultBufferView, NumRays);
			DispatchInlineIntersectionRays(RHICmdList, Scene.SceneView, Resources.RayBufferView, IntersectionResultBufferView, NumRays);
		}

		RHICmdList.SubmitAndBlockUntilGPUIdle();

		const FString GeometryName = Geometry->GetInitializer().DebugName.ToString();
		const TCHAR* TracePathName = GetTracePathName(TracePath);
		const int32 NumErrorsBefore = OutErrors.Num();

		auto ExpectTrue = [&OutErrors, &GeometryName, TracePathName](bool bCondition, const TCHAR* Description)
		{
			if (!bCondition)
			{
				OutErrors.Add(FString::Printf(TEXT("%s [%s]: %s"), *GeometryName, TracePathName, Description));
			}
		};

		const FExpectedRayHits bExpectedHits = GetExpectedRayHits(Shape);

		// Read back and validate occlusion trace results
		{
			const TArray<bool> bHits = ReadOcclusionResults(RHICmdList, OcclusionResultBuffer, NumRays);

			for (uint32 RayIndex = 0; RayIndex < NumRays; ++RayIndex)
			{
				ExpectTrue(bHits[RayIndex] == bExpectedHits[RayIndex], *FString::Printf(TEXT("occlusion ray %u is expected to %s"), RayIndex, bExpectedHits[RayIndex] ? TEXT("hit") : TEXT("miss")));
			}
		}

		// Read back and validate intersection trace results
		{
			const FBasicRayTracingIntersectionResult* MappedResults = (const FBasicRayTracingIntersectionResult*)RHICmdList.LockBuffer(IntersectionResultBuffer, 0, sizeof(FBasicRayTracingIntersectionResult) * NumRays, RLM_ReadOnly);
			check(MappedResults);

			for (uint32 RayIndex = 0; RayIndex < NumRays; ++RayIndex)
			{
				const bool bHit = MappedResults[RayIndex].HitT >= 0;
				ExpectTrue(bHit == bExpectedHits[RayIndex], *FString::Printf(TEXT("intersection ray %u is expected to %s"), RayIndex, bExpectedHits[RayIndex] ? TEXT("hit") : TEXT("miss")));

				if (bHit && bExpectedHits[RayIndex])
				{
					ExpectTrue(MappedResults[RayIndex].InstanceIndex == 0, *FString::Printf(TEXT("intersection ray %u is expected to hit instance 0"), RayIndex));

					// Only FRayTracingTestbedVertexFetchCHS writes it, the test geometries have far fewer primitives
					ExpectTrue(MappedResults[RayIndex].PrimitiveIndex != FRayTracingTestbedVertexFetchCHS::MismatchPrimitiveIndex,
						*FString::Printf(TEXT("intersection ray %u hit a triangle that the hit group record doesn't load from the vertex and index buffers of the geometry"), RayIndex));
				}
			}

			if (Shape == EGeometryShape::Triangle)
			{
				// expect hit primitive 0, barycentrics {0.5, 0.125}
				ExpectTrue(MappedResults[0].PrimitiveIndex == 0, TEXT("intersection ray 0 is expected to hit primitive 0"));
				ExpectTrue(FMath::IsNearlyEqual(MappedResults[0].Barycentrics[0], 0.5f) && FMath::IsNearlyEqual(MappedResults[0].Barycentrics[1], 0.125f),
					TEXT("intersection ray 0 is expected to hit at barycentrics {0.5, 0.125}"));
			}

			RHICmdList.UnlockBuffer(IntersectionResultBuffer);
		}

		return OutErrors.Num() == NumErrorsBefore;
	}

	// Builds a TLAS with a single instance of Geometry, traces the test rays through every available path and validates the results.
	// Shape selects the expected hits, it doesn't need to be the shape Geometry was created with (eg: after an update with different vertices).
	// Primitive index and barycentrics are only meaningful for the single triangle shape.
	// Pipeline: only traces through it, with the shader binding table the caller set up and committed.
	static bool TraceAndValidate(
		FRHICommandListImmediate& RHICmdList,
		const FResources& Resources,
		FRHIRayTracingGeometry* Geometry,
		EGeometryShape Shape,
		TArray<FString>& OutErrors,
		const FBasicRayTracingPipeline* Pipeline = nullptr)
	{
		const FTestScene Scene = CreateAndBuildScene(RHICmdList, Geometry, ERayTracingInstanceFlags::None);

		if (Pipeline)
		{
			return TraceAndValidatePath(RHICmdList, Resources, Scene, Geometry, Shape, ETracePath::RayGen, OutErrors, Pipeline);
		}

		bool bPassed = true;
		for (ETracePath TracePath : GetTracePaths())
		{
			bPassed &= TraceAndValidatePath(RHICmdList, Resources, Scene, Geometry, Shape, TracePath, OutErrors);
		}

		return bPassed;
	}

	static void CloneGeometry(FRHICommandListImmediate& RHICmdList, FRHIRayTracingGeometry* Dst, FRHIRayTracingGeometry* Src)
	{
		FRHIRayTracingAccelerationStructureCopyParams CopyParams;
		CopyParams.Dst = Dst;
		CopyParams.Src = Src;
		CopyParams.Mode = ERHIRayTracingAccelerationStructureCopyMode::Clone;
		RHICmdList.CopyAccelerationStructures(MakeConstArrayView(&CopyParams, 1));
	}

	static uint64 ReadGeometryAddress(FRHICommandListImmediate& RHICmdList, FRHIRayTracingGeometry* Geometry)
	{
		uint64 Address = 0;
		FRHIResource* Resources[] = { Geometry };

		// The address is written by the RHI thread, so flush before reading it and before the resource array goes out of scope.
		GDynamicRHI->RHIWriteResourceGPUAddresses(RHICmdList, 0, MakeConstArrayView(Resources), &Address);
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);

		return Address;
	}

	// Creates raw views of a zeroed buffer, which take over the lowest free bindless descriptors, including ones released just before.
	// Covers the descriptors released by a single geometry as long as fewer than NumDecoyViews free descriptors come before them.
	static TArray<FShaderResourceViewRHIRef> CreateDecoyViews(FRHICommandListImmediate& RHICmdList)
	{
		static constexpr uint32 NumDecoyViews = 4096;
		static constexpr uint32 DecoyBufferSize = 64 * 1024;

		TArray<uint8> ZeroData;
		ZeroData.SetNumZeroed(DecoyBufferSize);

		const FBufferRHIRef DecoyBuffer = UE::RHIResourceUtils::CreateBufferFromArray(
			RHICmdList,
			TEXT("RayTracingTestbedDecoy"),
			BUF_Static | BUF_ShaderResource | BUF_ByteAddressBuffer,
			ERHIAccess::SRVMask,
			MakeConstArrayView(ZeroData)
		);

		TArray<FShaderResourceViewRHIRef> DecoyViews;
		DecoyViews.Reserve(NumDecoyViews);

		for (uint32 Index = 0; Index < NumDecoyViews; ++Index)
		{
			DecoyViews.Add(RHICmdList.CreateShaderResourceView(DecoyBuffer, FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Raw)));
		}

		// Views may be created on the RHI thread
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);

		return DecoyViews;
	}

	// Compacts Geometry into a new geometry of CompactedSize bytes, moves the compacted memory into Geometry and releases the previous memory.
	static void CompactAndReplaceGeometry(FRHICommandListImmediate& RHICmdList, FRHIRayTracingGeometry* Geometry, uint64 CompactedSize)
	{
		// Same buffers and names as Geometry, so that its hit group data and memory attribution stay the same once it takes ownership of Dst.
		// Reading the RHI initializer is safe here since the RHI thread is flushed (TakeOwnership replaces it on the RHI thread).
		FRayTracingGeometryInitializer DstInitializer = Geometry->GetInitializer();
		DstInitializer.ResultSizeOverride = CompactedSize;

		FRayTracingGeometryRHIRef Dst = RHICmdList.CreateRayTracingGeometry(DstInitializer);

		FRHIRayTracingAccelerationStructureCopyParams CopyParams;
		CopyParams.Dst = Dst;
		CopyParams.Src = Geometry;
		CopyParams.Mode = ERHIRayTracingAccelerationStructureCopyMode::Compact;
		RHICmdList.CopyAccelerationStructures(MakeConstArrayView(&CopyParams, 1));

		{
			FRHIResourceReplaceBatcher Batcher(RHICmdList, 1);
			Batcher.EnqueueReplace(Geometry, Dst.GetReference());
		}

		// Geometry released its previous memory when taking ownership of Dst, which is now a null geometry.
		// Drop it and wait for the GPU so that tracing can't succeed by reading the stale memory.
		Dst.SafeRelease();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
	}

	static bool RunBasicRayTracing_RenderThread(TArray<FString>& OutErrors)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FResources Resources = CreateResources(RHICmdList);
		FRayTracingGeometryRHIRef Geometry = CreateAndBuildGeometry(RHICmdList, Resources, EGeometryShape::Triangle);

		return TraceAndValidate(RHICmdList, Resources, Geometry, EGeometryShape::Triangle, OutErrors);
	}

	static bool RunCopyAccelerationStructureClone_RenderThread(TArray<FString>& OutErrors)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FResources Resources = CreateResources(RHICmdList);
		FRayTracingGeometryRHIRef Source = CreateAndBuildGeometry(RHICmdList, Resources, EGeometryShape::Triangle);

		FRayTracingGeometryInitializer CloneInitializer = CreateGeometryInitializer(Resources, EGeometryShape::Triangle);
		CloneInitializer.DebugName = FName("DebugTriangleClone");
		FRayTracingGeometryRHIRef Clone = RHICmdList.CreateRayTracingGeometry(CloneInitializer);

		CloneGeometry(RHICmdList, Clone, Source);

		// Release the source so that tracing the clone can't succeed by reading its memory.
		Source.SafeRelease();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);

		return TraceAndValidate(RHICmdList, Resources, Clone, EGeometryShape::Triangle, OutErrors);
	}

	// Creates and builds Shape with a compacted size output and validates the size written by each GPU.
	// Returns the largest size of all GPUs, which the compaction destination must hold, or 0 after adding an error.
	static uint64 CreateAndBuildGeometryWithCompactedSize(
		FRHICommandListImmediate& RHICmdList,
		const FResources& Resources,
		EGeometryShape Shape,
		FRayTracingGeometryRHIRef& OutGeometry,
		TArray<FString>& OutErrors,
		TArray<FString>& OutInfo)
	{
		// Filled with a sentinel so that a missing write can be told apart from a written zero
		const uint64 SizeSentinel = 0xDEADBEEFDEADBEEFull;
		FBufferRHIRef SizeBuffer = UE::RHIResourceUtils::CreateBufferFromArray(
			RHICmdList,
			TEXT("RayTracingTestbedCompactedSize"),
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy,
			ERHIAccess::UAVCompute,
			MakeConstArrayView(&SizeSentinel, 1)
		);

		OutGeometry = CreateAndBuildGeometry(RHICmdList, Resources, Shape, SizeBuffer);

		RHICmdList.Transition(FRHITransitionInfo(SizeBuffer, ERHIAccess::UAVCompute, ERHIAccess::CopySrc));

		// With multiple GPUs, each GPU writes its own compacted size to its copy of the buffer
		FRHIGPUBufferReadback SizeReadback(TEXT("RayTracingTestbedCompactedSize"));
		SizeReadback.EnqueueCopy(RHICmdList, SizeBuffer, sizeof(uint64));
		RHICmdList.SubmitAndBlockUntilGPUIdle();

		const FString GeometryName = OutGeometry->GetInitializer().DebugName.ToString();
		const uint64 UncompactedSize = OutGeometry->GetSizeInfo().ResultSize;

		uint64 CompactedSize = 0;
		for (uint32 GPUIndex : SizeReadback.GetLastCopyGPUMask())
		{
			const uint64* MappedSize = (const uint64*)SizeReadback.Lock(sizeof(uint64), GPUIndex);
			check(MappedSize);
			const uint64 GPUCompactedSize = *MappedSize;
			SizeReadback.Unlock();

			if (GPUCompactedSize == SizeSentinel)
			{
				OutErrors.Add(FString::Printf(TEXT("%s: compacted size was not written by the build on GPU %u."), *GeometryName, GPUIndex));
				return 0;
			}

			if (GPUCompactedSize == 0 || GPUCompactedSize > UncompactedSize)
			{
				OutErrors.Add(FString::Printf(TEXT("%s: compacted size (%llu) on GPU %u is expected to be in (0, %llu]."), *GeometryName, GPUCompactedSize, GPUIndex, UncompactedSize));
				return 0;
			}

			OutInfo.Add(FString::Printf(TEXT("%s: compacted size on GPU %u: %llu / %llu bytes (%.1f%%)."), *GeometryName, GPUIndex, GPUCompactedSize, UncompactedSize, 100.0 * double(GPUCompactedSize) / double(UncompactedSize)));

			CompactedSize = FMath::Max(CompactedSize, GPUCompactedSize);
		}

		return CompactedSize;
	}

	static bool RunCopyAccelerationStructureCompact_RenderThread(EGeometryShape Shape, TArray<FString>& OutErrors, TArray<FString>& OutInfo)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FResources Resources = CreateResources(RHICmdList);

		// Backends may decide not to build small geometries with compaction support, in which case the compacted size can't be queried
		const FRayTracingGeometryInitializer GeometryInitializer = CreateGeometryInitializer(Resources, Shape);
		if (!RHIIsRayTracingGeometryCompactable(GeometryInitializer))
		{
			OutInfo.Add(FString::Printf(TEXT("%s: skipped, the RHI doesn't build this geometry with compaction support."), *GeometryInitializer.DebugName.ToString()));
			return true;
		}

		FRayTracingGeometryRHIRef Geometry;
		const uint64 CompactedSize = CreateAndBuildGeometryWithCompactedSize(RHICmdList, Resources, Shape, Geometry, OutErrors, OutInfo);
		if (CompactedSize == 0)
		{
			return false;
		}

		const FString GeometryName = Geometry->GetInitializer().DebugName.ToString();

		const uint64 AddressBefore = ReadGeometryAddress(RHICmdList, Geometry);

		CompactAndReplaceGeometry(RHICmdList, Geometry, CompactedSize);

		const uint64 AddressAfter = ReadGeometryAddress(RHICmdList, Geometry);
		if (AddressAfter == AddressBefore)
		{
			OutErrors.Add(FString::Printf(TEXT("%s: address is expected to change after replacing it with the compacted copy (0x%llx)."), *GeometryName, AddressAfter));
		}

		// Geometry took the compaction destination's initializer, which marks it as compacted
		const bool bStillEligible = RHIIsRayTracingGeometryCompactable(Geometry->GetInitializer());
		if (bStillEligible)
		{
			OutErrors.Add(FString::Printf(TEXT("%s: a compacted geometry is expected to be no longer eligible for compaction."), *GeometryName));
		}

		// With multiple GPUs, the rays are traced on every GPU but the results are only read back from the first one
		const bool bTraceOK = TraceAndValidate(RHICmdList, Resources, Geometry, Shape, OutErrors);

		return bTraceOK && AddressAfter != AddressBefore && !bStillEligible;
	}

	// Builds several geometries in one call, only some of them with a compacted size output, at non-zero offsets of a shared buffer.
	// Backends map builds to their size results differently (by build index, or by counting the builds with an output), which a single build at offset 0 can't catch.
	static bool RunCopyAccelerationStructureCompactMultipleBuilds_RenderThread(TArray<FString>& OutErrors, TArray<FString>& OutInfo)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FResources Resources = CreateResources(RHICmdList);

		// The half grid has half the triangles of the grid, so it compacts to a smaller size and swapped results can be told apart
		const FRayTracingGeometryInitializer GridInitializer = CreateGeometryInitializer(Resources, EGeometryShape::Grid);
		FRayTracingGeometryInitializer HalfGridInitializer = GridInitializer;
		HalfGridInitializer.DebugName = FName("DebugHalfGrid");
		HalfGridInitializer.Segments[0].NumPrimitives /= 2;
		HalfGridInitializer.TotalPrimitiveCount = HalfGridInitializer.Segments[0].NumPrimitives;

		if (!RHIIsRayTracingGeometryCompactable(GridInitializer) || !RHIIsRayTracingGeometryCompactable(HalfGridInitializer))
		{
			OutInfo.Add(TEXT("Multiple builds: skipped, the RHI doesn't build the grids with compaction support."));
			return true;
		}

		// Slots 0 and 3 aren't targeted by any build, so a write at a wrong offset shows up as an overwritten sentinel
		const uint64 SizeSentinel = 0xDEADBEEFDEADBEEFull;
		constexpr uint32 NumSizeSlots = 4;
		constexpr uint32 GridSlot = 2;
		constexpr uint32 HalfGridSlot = 1;
		const uint64 InitialSizes[NumSizeSlots] = { SizeSentinel, SizeSentinel, SizeSentinel, SizeSentinel };

		FBufferRHIRef SizeBuffer = UE::RHIResourceUtils::CreateBufferFromArray(
			RHICmdList,
			TEXT("RayTracingTestbedCompactedSizes"),
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy,
			ERHIAccess::UAVCompute,
			MakeConstArrayView(InitialSizes)
		);

		FRayTracingGeometryRHIRef NoOutputGeometry = RHICmdList.CreateRayTracingGeometry(HalfGridInitializer);
		FRayTracingGeometryRHIRef Grid = RHICmdList.CreateRayTracingGeometry(GridInitializer);
		FRayTracingGeometryRHIRef HalfGrid = RHICmdList.CreateRayTracingGeometry(HalfGridInitializer);

		// The first build has no output, and the output slots are in a different order than the builds
		FRayTracingGeometryBuildParams BuildParams[3];
		BuildParams[0].Geometry = NoOutputGeometry;
		BuildParams[1].Geometry = Grid;
		BuildParams[1].CompactedSizeOutputBuffer = SizeBuffer;
		BuildParams[1].CompactedSizeOutputOffset = GridSlot * sizeof(uint64);
		BuildParams[2].Geometry = HalfGrid;
		BuildParams[2].CompactedSizeOutputBuffer = SizeBuffer;
		BuildParams[2].CompactedSizeOutputOffset = HalfGridSlot * sizeof(uint64);

		BuildGeometriesInSingleCall(RHICmdList, MakeConstArrayView(BuildParams));

		RHICmdList.Transition(FRHITransitionInfo(SizeBuffer, ERHIAccess::UAVCompute, ERHIAccess::CopySrc));

		FRHIGPUBufferReadback SizeReadback(TEXT("RayTracingTestbedCompactedSizes"));
		SizeReadback.EnqueueCopy(RHICmdList, SizeBuffer, sizeof(InitialSizes));
		RHICmdList.SubmitAndBlockUntilGPUIdle();

		bool bSizesOK = true;
		uint64 GridCompactedSize = 0;
		for (uint32 GPUIndex : SizeReadback.GetLastCopyGPUMask())
		{
			uint64 Sizes[NumSizeSlots];
			{
				const uint64* MappedSizes = (const uint64*)SizeReadback.Lock(sizeof(Sizes), GPUIndex);
				check(MappedSizes);
				FMemory::Memcpy(Sizes, MappedSizes, sizeof(Sizes));
				SizeReadback.Unlock();
			}

			for (uint32 UnusedSlot : { 0u, 3u })
			{
				if (Sizes[UnusedSlot] != SizeSentinel)
				{
					OutErrors.Add(FString::Printf(TEXT("Multiple builds: slot %u was written on GPU %u (0x%llx), but no build has an output there."), UnusedSlot, GPUIndex, Sizes[UnusedSlot]));
					bSizesOK = false;
				}
			}

			const uint64 GridSize = Sizes[GridSlot];
			const uint64 HalfGridSize = Sizes[HalfGridSlot];

			if (GridSize == SizeSentinel || HalfGridSize == SizeSentinel)
			{
				OutErrors.Add(FString::Printf(TEXT("Multiple builds: compacted sizes were not written on GPU %u (grid 0x%llx, half grid 0x%llx)."), GPUIndex, GridSize, HalfGridSize));
				bSizesOK = false;
				continue;
			}

			if (GridSize == 0 || GridSize > Grid->GetSizeInfo().ResultSize || HalfGridSize == 0 || HalfGridSize > HalfGrid->GetSizeInfo().ResultSize)
			{
				OutErrors.Add(FString::Printf(TEXT("Multiple builds: compacted sizes on GPU %u are out of range (grid %llu of %llu, half grid %llu of %llu)."),
					GPUIndex, GridSize, Grid->GetSizeInfo().ResultSize, HalfGridSize, HalfGrid->GetSizeInfo().ResultSize));
				bSizesOK = false;
				continue;
			}

			if (HalfGridSize >= GridSize)
			{
				OutErrors.Add(FString::Printf(TEXT("Multiple builds: the half grid is expected to compact to less than the grid on GPU %u (half grid %llu, grid %llu), the results may be mapped to the wrong builds."),
					GPUIndex, HalfGridSize, GridSize));
				bSizesOK = false;
			}

			OutInfo.Add(FString::Printf(TEXT("Multiple builds: compacted sizes on GPU %u: grid %llu, half grid %llu bytes."), GPUIndex, GridSize, HalfGridSize));

			GridCompactedSize = FMath::Max(GridCompactedSize, GridSize);
		}

		if (!bSizesOK)
		{
			return false;
		}

		// The size read from the grid's slot must be enough to hold its compacted acceleration structure
		CompactAndReplaceGeometry(RHICmdList, Grid, GridCompactedSize);

		return TraceAndValidate(RHICmdList, Resources, Grid, EGeometryShape::Grid, OutErrors);
	}

	// Clones a built grid into a geometry that has the shifted grid vertices, then updates the clone with them: the update must not affect the source.
	static bool RunCopyAccelerationStructureCloneAndUpdate_RenderThread(TArray<FString>& OutErrors)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FResources Resources = CreateResources(RHICmdList);

		constexpr bool bAllowUpdate = true;
		FRayTracingGeometryRHIRef Source = CreateAndBuildGeometry(RHICmdList, Resources, EGeometryShape::Grid, nullptr, bAllowUpdate);
		FRayTracingGeometryRHIRef Clone = RHICmdList.CreateRayTracingGeometry(CreateGeometryInitializer(Resources, EGeometryShape::ShiftedGrid, bAllowUpdate));

		CloneGeometry(RHICmdList, Clone, Source);

		bool bPassed = true;

		// Before the update the clone still has the source vertices
		if (!TraceAndValidate(RHICmdList, Resources, Clone, EGeometryShape::Grid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the clone failed before the update."));
			bPassed = false;
		}

		BuildGeometry(RHICmdList, Clone, EAccelerationStructureBuildMode::Update);

		if (!TraceAndValidate(RHICmdList, Resources, Clone, EGeometryShape::ShiftedGrid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the clone failed after updating it with the shifted vertices."));
			bPassed = false;
		}

		if (!TraceAndValidate(RHICmdList, Resources, Source, EGeometryShape::Grid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the source failed after updating the clone."));
			bPassed = false;
		}

		return bPassed;
	}

	// Updates a never built geometry that has the shifted grid vertices from a built grid (out-of-place update): the update must not affect the source.
	// Then updates the geometry from the same source again after switching its vertices back to the grid ones, and finally in place.
	static bool RunUpdateFromSourceGeometry_RenderThread(TArray<FString>& OutErrors)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FResources Resources = CreateResources(RHICmdList);

		constexpr bool bAllowUpdate = true;
		FRayTracingGeometryRHIRef Source = CreateAndBuildGeometry(RHICmdList, Resources, EGeometryShape::Grid, nullptr, bAllowUpdate);
		FRayTracingGeometryRHIRef Geometry = RHICmdList.CreateRayTracingGeometry(CreateGeometryInitializer(Resources, EGeometryShape::ShiftedGrid, bAllowUpdate));

		UpdateGeometryFromSource(RHICmdList, Geometry, Source);

		bool bPassed = true;

		if (!TraceAndValidate(RHICmdList, Resources, Geometry, EGeometryShape::ShiftedGrid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the geometry failed after updating it from the source with the shifted vertices."));
			bPassed = false;
		}

		if (!TraceAndValidate(RHICmdList, Resources, Source, EGeometryShape::Grid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the source failed after updating the geometry from it."));
			bPassed = false;
		}

		// The geometry now holds an acceleration structure, which the update must replace with the refitted one of the source
		const FRayTracingGeometrySegment GridSegment = CreateGeometryInitializer(Resources, EGeometryShape::Grid, bAllowUpdate).Segments[0];
		UpdateGeometryFromSource(RHICmdList, Geometry, Source, MakeConstArrayView(&GridSegment, 1));

		if (!TraceAndValidate(RHICmdList, Resources, Geometry, EGeometryShape::Grid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the geometry failed after updating it again from the source with the grid vertices."));
			bPassed = false;
		}

		// The result of an out-of-place update can be updated in place
		const FRayTracingGeometrySegment ShiftedGridSegment = CreateGeometryInitializer(Resources, EGeometryShape::ShiftedGrid, bAllowUpdate).Segments[0];
		FRayTracingGeometryBuildParams InPlaceUpdateParams;
		InPlaceUpdateParams.Geometry = Geometry;
		InPlaceUpdateParams.BuildMode = EAccelerationStructureBuildMode::Update;
		InPlaceUpdateParams.Segments = MakeConstArrayView(&ShiftedGridSegment, 1);
		const uint64 InPlaceUpdateScratchSize = Geometry->GetSizeInfo().UpdateScratchSize;
		::RayTracing::BuildAccelerationStructures(RHICmdList, MakeConstArrayView(&InPlaceUpdateParams, 1), MakeConstArrayView(&InPlaceUpdateScratchSize, 1));

		if (!TraceAndValidate(RHICmdList, Resources, Geometry, EGeometryShape::ShiftedGrid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the geometry failed after updating it in place with the shifted vertices."));
			bPassed = false;
		}

		if (!TraceAndValidate(RHICmdList, Resources, Source, EGeometryShape::Grid, OutErrors))
		{
			OutErrors.Add(TEXT("Tracing the source failed after all updates of the geometry."));
			bPassed = false;
		}

		return bPassed;
	}

	enum class EOpacityMicromapPattern : uint8
	{
		// Parity of the lattice square that holds each micro-triangle: even squares are transparent, odd ones are not.
		Checkerboard,

		// Bit i of a fixed constant picks the state of micro-triangle i. A checkerboard can't see some wrong micro-triangle orders, such as two
		// siblings swapped between squares of the same parity, this pattern can.
		Scrambled,
	};

	struct FOpacityMicromapTestEntry
	{
		const TCHAR* Name;
		EOpacityMicromapPattern Pattern;
		uint16 SubdivisionLevel;
		bool bTwoState;
	};

	// The micromaps of the test micromap array, in array order.
	static constexpr FOpacityMicromapTestEntry OpacityMicromapTestEntries[] =
	{
		{ TEXT("L1_Checkerboard"),       EOpacityMicromapPattern::Checkerboard, 1, true },
		{ TEXT("L2_Checkerboard"),       EOpacityMicromapPattern::Checkerboard, 2, true },
		{ TEXT("L3_Checkerboard"),       EOpacityMicromapPattern::Checkerboard, 3, true },
		{ TEXT("L4_Checkerboard"),       EOpacityMicromapPattern::Checkerboard, 4, true },
		{ TEXT("L3_Scrambled"),          EOpacityMicromapPattern::Scrambled,    3, true },
		{ TEXT("L3_Checkerboard4State"), EOpacityMicromapPattern::Checkerboard, 3, false },
	};

	struct FOpacityMicromapTestTriangle
	{
		const TCHAR* Name;

		// Index into OpacityMicromapTestEntries, or INDEX_NONE to link the triangle to the special index of SpecialState.
		int32 MicromapIndex;
		EOpacityMicromapState SpecialState;

		// Stores the triangle as (V1, V2, V0). The micro-triangle layout follows the stored vertex order, so the pattern must rotate with it.
		bool bRotateVertices;
	};

	// One BLAS mixes special indices and micromap array entries, like a baked mesh whose uniform triangles get a special index.
	static constexpr FOpacityMicromapTestTriangle OpacityMicromapTestTriangles[] =
	{
		{ TEXT("SpecialIndex_Transparent"),        INDEX_NONE, EOpacityMicromapState::Transparent,        false },
		{ TEXT("SpecialIndex_Opaque"),             INDEX_NONE, EOpacityMicromapState::Opaque,             false },
		{ TEXT("SpecialIndex_UnknownTransparent"), INDEX_NONE, EOpacityMicromapState::UnknownTransparent, false },
		{ TEXT("SpecialIndex_UnknownOpaque"),      INDEX_NONE, EOpacityMicromapState::UnknownOpaque,      false },
		{ TEXT("L1_Checkerboard"),                 0,          EOpacityMicromapState::Transparent,        false },
		{ TEXT("L2_Checkerboard"),                 1,          EOpacityMicromapState::Transparent,        false },
		{ TEXT("L3_Checkerboard"),                 2,          EOpacityMicromapState::Transparent,        false },
		{ TEXT("L4_Checkerboard"),                 3,          EOpacityMicromapState::Transparent,        false },
		{ TEXT("L3_Scrambled"),                    4,          EOpacityMicromapState::Transparent,        false },
		{ TEXT("L3_Checkerboard4State"),           5,          EOpacityMicromapState::Transparent,        false },
		{ TEXT("L3_Checkerboard_Rotated"),         2,          EOpacityMicromapState::Transparent,        true },
	};

	static constexpr uint32 NumOpacityMicromapTestTriangles = UE_ARRAY_COUNT(OpacityMicromapTestTriangles);

	static EOpacityMicromapState GetMicroTriangleState(const FOpacityMicromapTestEntry& Entry, uint32 MicroTriangleIndex)
	{
		if (Entry.Pattern == EOpacityMicromapPattern::Scrambled)
		{
			constexpr uint64 ScrambledBits = 0x9E3779B97F4A7C15ull;
			return ((ScrambledBits >> (MicroTriangleIndex % 64)) & 1) != 0 ? EOpacityMicromapState::Opaque : EOpacityMicromapState::Transparent;
		}

		// The tripled centroid of a micro-triangle is strictly inside one lattice square, scaled by 3.
		const UE::OpacityMicromap::FMicroTriangleCorners MicroTriangle = UE::OpacityMicromap::GetMicroTriangleCorners(MicroTriangleIndex, Entry.SubdivisionLevel);
		const FIntPoint TripledCentroid = MicroTriangle.Corners[0] + MicroTriangle.Corners[1] + MicroTriangle.Corners[2];
		const bool bOddSquare = ((TripledCentroid.X / 3 + TripledCentroid.Y / 3) & 1) != 0;

		if (!bOddSquare)
		{
			return EOpacityMicromapState::Transparent;
		}

		if (Entry.bTwoState)
		{
			return EOpacityMicromapState::Opaque;
		}

		// Cycle through the other states so that every 2-bit code appears in the 4-state micromap.
		static constexpr EOpacityMicromapState NonTransparentStates[] = { EOpacityMicromapState::Opaque, EOpacityMicromapState::UnknownTransparent, EOpacityMicromapState::UnknownOpaque };
		return NonTransparentStates[MicroTriangleIndex % UE_ARRAY_COUNT(NonTransparentStates)];
	}

	// Packs one micromap in the DXR OC1 format: micro-triangles in curve order, 1 or 2 bits each, least significant bits first.
	static void PackMicromap(const FOpacityMicromapTestEntry& Entry, TArray<uint8>& OutData)
	{
		const uint32 BitsPerMicroTriangle = Entry.bTwoState ? 1 : 2;
		const uint32 StateMask = (1u << BitsPerMicroTriangle) - 1;
		const uint32 NumMicroTriangles = UE::OpacityMicromap::GetNumMicroTriangles(Entry.SubdivisionLevel);

		const int32 FirstByte = OutData.Num();
		OutData.AddZeroed(FMath::DivideAndRoundUp(NumMicroTriangles * BitsPerMicroTriangle, 8u));

		for (uint32 MicroTriangleIndex = 0; MicroTriangleIndex < NumMicroTriangles; ++MicroTriangleIndex)
		{
			const uint32 Bit = MicroTriangleIndex * BitsPerMicroTriangle;
			const uint32 Code = uint32(GetMicroTriangleState(Entry, MicroTriangleIndex)) & StateMask;
			OutData[FirstByte + Bit / 8] |= uint8(Code << (Bit % 8));
		}
	}

	struct FOpacityMicromapTestRay
	{
		uint32 TriangleIndex;

		// Micro-triangle the ray aims at, 0 for a special index triangle.
		uint32 MicroTriangleIndex;

		bool bExpectedHit;
	};

	struct FOpacityMicromapTestResources
	{
		FBufferRHIRef VertexBuffer;
		FBufferRHIRef IndexBuffer;
		FBufferRHIRef MicromapIndexBuffer;

		FBufferRHIRef MicromapInputBuffer;
		FOpacityMicromapArrayRHIRef MicromapArray;

		FBufferRHIRef RayBuffer;
		FShaderResourceViewRHIRef RayBufferView;
		TArray<FOpacityMicromapTestRay> Rays;
	};

	static FOpacityMicromapTestResources CreateOpacityMicromapTestResources(FRHICommandListImmediate& RHICmdList)
	{
		FOpacityMicromapTestResources Resources;

		TArray<uint8> MicromapData;
		TArray<FRHIOpacityMicromapDesc> MicromapDescs;
		FRHIOpacityMicromapArrayDesc MicromapArrayDesc;
		MicromapArrayDesc.DebugName = FDebugName(FName("RayTracingTestbedOpacityMicromapArray"));

		for (const FOpacityMicromapTestEntry& Entry : OpacityMicromapTestEntries)
		{
			const ERHIOpacityMicromapFormat Format = Entry.bTwoState ? ERHIOpacityMicromapFormat::TwoState : ERHIOpacityMicromapFormat::FourState;

			FRHIOpacityMicromapDesc& MicromapDesc = MicromapDescs.AddDefaulted_GetRef();
			MicromapDesc.ByteOffset = uint32(MicromapData.Num());
			MicromapDesc.SubdivisionLevel = Entry.SubdivisionLevel;
			MicromapDesc.Format = Format;

			PackMicromap(Entry, MicromapData);

			FRHIOpacityMicromapHistogramEntry* HistogramEntry = MicromapArrayDesc.HistogramDesc.FindByPredicate(
				[&Entry, Format](const FRHIOpacityMicromapHistogramEntry& Candidate)
				{
					return Candidate.SubdivisionLevel == Entry.SubdivisionLevel && Candidate.Format == Format;
				});

			if (HistogramEntry == nullptr)
			{
				HistogramEntry = &MicromapArrayDesc.HistogramDesc.AddDefaulted_GetRef();
				HistogramEntry->SubdivisionLevel = Entry.SubdivisionLevel;
				HistogramEntry->Format = Format;
			}

			++HistogramEntry->Num;
		}

		Resources.MicromapArray = RHICmdList.CreateOpacityMicromapArray(MicromapArrayDesc);
		Resources.MicromapInputBuffer = UE::RHIResourceUtils::CreateBufferFromArray(RHICmdList, TEXT("RayTracingTestbedOpacityMicromapInput"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, ERHIAccess::SRVMask, MakeConstArrayView(MicromapData));

		{
			FRHIOpacityMicromapBuildParams BuildParams;
			BuildParams.MicromapArray = Resources.MicromapArray;
			BuildParams.InputBuffer = Resources.MicromapInputBuffer;
			BuildParams.Descs = MicromapDescs;

			const uint64 BuildScratchSize = Resources.MicromapArray->GetSizeInfo().BuildScratchSize;
			::RayTracing::BuildAccelerationStructures(RHICmdList, MakeConstArrayView(&BuildParams, 1), MakeConstArrayView(&BuildScratchSize, 1));
		}

		// Each triangle is a copy of (0,0,0) (1,0,0) (0,1,0), offset along x so that no ray can reach another triangle.
		TArray<FVector3f> Positions;
		TArray<uint16> Indices;
		TArray<uint32> MicromapIndices;
		TArray<FBasicRayTracingRay> RayData;

		for (uint32 TriangleIndex = 0; TriangleIndex < NumOpacityMicromapTestTriangles; ++TriangleIndex)
		{
			const FOpacityMicromapTestTriangle& Triangle = OpacityMicromapTestTriangles[TriangleIndex];

			const FVector3f Offset(2.0f * float(TriangleIndex), 0.0f, 0.0f);
			const FVector3f Corners[3] = { Offset, Offset + FVector3f(1.0f, 0.0f, 0.0f), Offset + FVector3f(0.0f, 1.0f, 0.0f) };
			const FVector3f StoredVertices[3] =
			{
				Corners[Triangle.bRotateVertices ? 1 : 0],
				Corners[Triangle.bRotateVertices ? 2 : 1],
				Corners[Triangle.bRotateVertices ? 0 : 2],
			};

			for (const FVector3f& Vertex : StoredVertices)
			{
				Indices.Add(uint16(Positions.Num()));
				Positions.Add(Vertex);
			}

			// Barycentrics (U, V) are the weights of the second and third stored vertices, as in the micromap layout.
			auto AddRay = [&RayData, &Resources, &StoredVertices, TriangleIndex](float U, float V, uint32 MicroTriangleIndex, bool bExpectedHit)
			{
				const FVector3f Target = StoredVertices[0] + U * (StoredVertices[1] - StoredVertices[0]) + V * (StoredVertices[2] - StoredVertices[0]);
				RayData.Add(FBasicRayTracingRay{ { Target.X, Target.Y, -1.0f }, 0xFFFFFFFF, { 0.0f, 0.0f, 1.0f }, 100000.0f });
				Resources.Rays.Add(FOpacityMicromapTestRay{ TriangleIndex, MicroTriangleIndex, bExpectedHit });
			};

			// The test shaders force opaque rays, which makes unknown micro-triangles opaque, so only transparent ones are expected to miss.
			if (Triangle.MicromapIndex == INDEX_NONE)
			{
				MicromapIndices.Add(GetOpacityMicromapSpecialIndex(Triangle.SpecialState));
				AddRay(1.0f / 3.0f, 1.0f / 3.0f, 0, Triangle.SpecialState != EOpacityMicromapState::Transparent);
				continue;
			}

			MicromapIndices.Add(uint32(Triangle.MicromapIndex));

			const FOpacityMicromapTestEntry& Entry = OpacityMicromapTestEntries[Triangle.MicromapIndex];
			const float TripledLatticeScale = 1.0f / float(3 << Entry.SubdivisionLevel);

			for (uint32 MicroTriangleIndex = 0; MicroTriangleIndex < UE::OpacityMicromap::GetNumMicroTriangles(Entry.SubdivisionLevel); ++MicroTriangleIndex)
			{
				const UE::OpacityMicromap::FMicroTriangleCorners MicroTriangle = UE::OpacityMicromap::GetMicroTriangleCorners(MicroTriangleIndex, Entry.SubdivisionLevel);
				const FIntPoint TripledCentroid = MicroTriangle.Corners[0] + MicroTriangle.Corners[1] + MicroTriangle.Corners[2];

				AddRay(TripledCentroid.X * TripledLatticeScale, TripledCentroid.Y * TripledLatticeScale, MicroTriangleIndex, GetMicroTriangleState(Entry, MicroTriangleIndex) != EOpacityMicromapState::Transparent);
			}
		}

		Resources.VertexBuffer = UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedOpacityMicromapVB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(Positions));
		Resources.IndexBuffer = UE::RHIResourceUtils::CreateIndexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedOpacityMicromapIB"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(Indices));
		Resources.MicromapIndexBuffer = UE::RHIResourceUtils::CreateIndexBufferFromArray(RHICmdList, TEXT("RayTracingTestbedOpacityMicromapIndices"), EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource, MakeConstArrayView(MicromapIndices));

		Resources.RayBuffer = UE::RHIResourceUtils::CreateBufferFromArray(RHICmdList, TEXT("RayTracingTestbedOpacityMicromapRays"), BUF_Static | BUF_ShaderResource | BUF_StructuredBuffer, ERHIAccess::SRVMask, MakeConstArrayView(RayData));
		Resources.RayBufferView = RHICmdList.CreateShaderResourceView(Resources.RayBuffer,
			FRHIViewDesc::CreateBufferSRV()
			.SetType(FRHIViewDesc::EBufferType::Structured)
			.SetStride(sizeof(FBasicRayTracingRay))
			.SetNumElements(RayData.Num())
		);

		return Resources;
	}

	static FRayTracingGeometryRHIRef CreateAndBuildOpacityMicromapTestGeometry(FRHICommandListImmediate& RHICmdList, const FOpacityMicromapTestResources& Resources, bool bForceOpaqueSegment)
	{
		FRayTracingGeometryInitializer GeometryInitializer;
		GeometryInitializer.DebugName = bForceOpaqueSegment ? FName("DebugOpacityMicromapsForceOpaque") : FName("DebugOpacityMicromaps");
		GeometryInitializer.IndexBuffer = Resources.IndexBuffer;
		GeometryInitializer.IndexBufferStride = sizeof(uint16);
		GeometryInitializer.GeometryType = RTGT_Triangles;
		GeometryInitializer.bFastBuild = false;

		FRayTracingGeometrySegment Segment;
		Segment.VertexBuffer = Resources.VertexBuffer;
		Segment.NumPrimitives = NumOpacityMicromapTestTriangles;
		Segment.MaxVertices = 3 * NumOpacityMicromapTestTriangles;
		Segment.bForceOpaque = bForceOpaqueSegment;
		GeometryInitializer.Segments.Add(Segment);
		GeometryInitializer.TotalPrimitiveCount = Segment.NumPrimitives;

		FRHIRayTracingGeometryOpacityMicromapLink OpacityMicromapLink;
		OpacityMicromapLink.MicromapArray = Resources.MicromapArray;
		OpacityMicromapLink.IndexBuffer = Resources.MicromapIndexBuffer;
		OpacityMicromapLink.IndexFormat = ERHIOpacityMicromapIndexFormat::Uint32;
		OpacityMicromapLink.BaseLocation = 0;
		GeometryInitializer.SegmentsOpacityMicromaps.Add(OpacityMicromapLink);

		FRayTracingGeometryRHIRef Geometry = RHICmdList.CreateRayTracingGeometry(GeometryInitializer);

		BuildGeometry(RHICmdList, Geometry, EAccelerationStructureBuildMode::Build);

		return Geometry;
	}

	// Reports one error per triangle with wrong rays rather than per ray, so that a broken layout stays readable.
	static bool TraceOpacityMicromapTestAndValidate(
		FRHICommandListImmediate& RHICmdList,
		const FOpacityMicromapTestResources& Resources,
		FRHIRayTracingGeometry* Geometry,
		ETracePath TracePath,
		ERayTracingInstanceFlags InstanceFlags,
		const FString& VariantName,
		TArray<FString>& OutErrors)
	{
		const uint32 NumTestRays = Resources.Rays.Num();

		FUnorderedAccessViewRHIRef OcclusionResultBufferView;
		FBufferRHIRef OcclusionResultBuffer = CreateResultBuffer<uint32>(RHICmdList, TEXT("OpacityMicromapOcclusionResultBuffer"), NumTestRays, OcclusionResultBufferView);

		const FTestScene Scene = CreateAndBuildScene(RHICmdList, Geometry, InstanceFlags);

		if (TracePath == ETracePath::RayGen)
		{
			DispatchBasicOcclusionRays(RHICmdList, Scene.SceneView, Geometry, Resources.RayBufferView, OcclusionResultBufferView, NumTestRays);
		}
		else
		{
			DispatchInlineOcclusionRays(RHICmdList, Scene.SceneView, Resources.RayBufferView, OcclusionResultBufferView, NumTestRays);
		}

		RHICmdList.SubmitAndBlockUntilGPUIdle();

		const TArray<bool> bHits = ReadOcclusionResults(RHICmdList, OcclusionResultBuffer, NumTestRays);

		struct FTriangleResult
		{
			uint32 NumRays = 0;
			uint32 NumWrongRays = 0;
			int32 FirstWrongRay = INDEX_NONE;
		};

		TArray<FTriangleResult> TriangleResults;
		TriangleResults.SetNum(NumOpacityMicromapTestTriangles);

		for (uint32 RayIndex = 0; RayIndex < NumTestRays; ++RayIndex)
		{
			const FOpacityMicromapTestRay& Ray = Resources.Rays[RayIndex];
			FTriangleResult& TriangleResult = TriangleResults[Ray.TriangleIndex];
			++TriangleResult.NumRays;

			if (bHits[RayIndex] != Ray.bExpectedHit)
			{
				++TriangleResult.NumWrongRays;
				if (TriangleResult.FirstWrongRay == INDEX_NONE)
				{
					TriangleResult.FirstWrongRay = RayIndex;
				}
			}
		}

		bool bPassed = true;

		for (uint32 TriangleIndex = 0; TriangleIndex < NumOpacityMicromapTestTriangles; ++TriangleIndex)
		{
			const FTriangleResult& TriangleResult = TriangleResults[TriangleIndex];
			if (TriangleResult.NumWrongRays > 0)
			{
				const FOpacityMicromapTestRay& FirstWrongRay = Resources.Rays[TriangleResult.FirstWrongRay];
				OutErrors.Add(FString::Printf(TEXT("%s [%s]: %u/%u rays wrong (first: micro-triangle %u is expected to %s)"),
					OpacityMicromapTestTriangles[TriangleIndex].Name, *VariantName, TriangleResult.NumWrongRays, TriangleResult.NumRays,
					FirstWrongRay.MicroTriangleIndex, FirstWrongRay.bExpectedHit ? TEXT("hit") : TEXT("miss")));
				bPassed = false;
			}
		}

		return bPassed;
	}

	static bool RunOpacityMicromap_RenderThread(TArray<FString>& OutErrors)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		const FOpacityMicromapTestResources Resources = CreateOpacityMicromapTestResources(RHICmdList);
		const TArray<ETracePath, TInlineAllocator<2>> TracePaths = GetTracePaths();

		bool bPassed = true;

		for (bool bForceOpaqueSegment : { false, true })
		{
			FRayTracingGeometryRHIRef Geometry = CreateAndBuildOpacityMicromapTestGeometry(RHICmdList, Resources, bForceOpaqueSegment);

			for (ERayTracingInstanceFlags InstanceFlags : { ERayTracingInstanceFlags::None, ERayTracingInstanceFlags::ForceOpaque })
			{
				const bool bForceOpaqueInstance = InstanceFlags == ERayTracingInstanceFlags::ForceOpaque;
				const TCHAR* ForceOpaqueName = bForceOpaqueSegment
					? (bForceOpaqueInstance ? TEXT("Segment+Instance") : TEXT("Segment"))
					: (bForceOpaqueInstance ? TEXT("Instance") : TEXT("None"));

				for (ETracePath TracePath : TracePaths)
				{
					const FString VariantName = FString::Printf(TEXT("%s, ForceOpaque=%s"), GetTracePathName(TracePath), ForceOpaqueName);
					bPassed &= TraceOpacityMicromapTestAndValidate(RHICmdList, Resources, Geometry, TracePath, InstanceFlags, VariantName, OutErrors);
				}
			}
		}

		return bPassed;
	}

	// A persistent hit group record bound to a geometry goes stale when the geometry takes over the compacted acceleration structure, since TakeOwnership()
	// releases the hit group parameters the record copied. Committing the table without any new binding has to rebind the record: the renderer relies on it
	// on frames where compaction changes no binding (SetRayTracingBindings pass).
	static bool RunCopyAccelerationStructureCompactPersistentSBT_RenderThread(TArray<FString>& OutErrors, TArray<FString>& OutInfo)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		if (!CanUseRayTracingShaders(GMaxRHIShaderPlatform) || !GRHIGlobals.RayTracing.SupportsPersistentSBTs)
		{
			OutInfo.Add(TEXT("Skipped, the RHI doesn't support ray tracing shaders and persistent shader binding tables."));
			return true;
		}

		const FResources Resources = CreateResources(RHICmdList);

		if (!RHIIsRayTracingGeometryCompactable(CreateGeometryInitializer(Resources, EGeometryShape::Grid)))
		{
			OutInfo.Add(TEXT("Skipped, the RHI doesn't build the grid geometry with compaction support."));
			return true;
		}

		FRayTracingGeometryRHIRef Geometry;
		const uint64 CompactedSize = CreateAndBuildGeometryWithCompactedSize(RHICmdList, Resources, EGeometryShape::Grid, Geometry, OutErrors, OutInfo);
		if (CompactedSize == 0)
		{
			return false;
		}

		const FString GeometryName = Geometry->GetInitializer().DebugName.ToString();

		const FBasicRayTracingPipeline Pipeline = CreatePersistentSBTPipeline(RHICmdList, GMaxRHIShaderPlatform, Geometry);

		if (!TraceAndValidate(RHICmdList, Resources, Geometry, EGeometryShape::Grid, OutErrors, &Pipeline))
		{
			OutErrors.Add(FString::Printf(TEXT("%s: tracing through the persistent shader binding table failed before compaction."), *GeometryName));
			return false;
		}

		CompactAndReplaceGeometry(RHICmdList, Geometry, CompactedSize);

		// Without bindless, the stale record holds the addresses of the same vertex and index buffers, so it can't be told apart from a rebound one.
		// With bindless, it holds the descriptors that TakeOwnership() released, which keep their contents until they are reused. Descriptors are
		// allocated first-fit, so views of a zeroed buffer take them over and a record that wasn't rebound loads the wrong triangles.
		if (!IsBindlessEnabledForRayTracing(FShaderPlatformConfig::GetBindlessConfiguration(GMaxRHIShaderPlatform)))
		{
			OutInfo.Add(TEXT("Bindless ray tracing resources are disabled: tracing can't tell a stale hit group record from a rebound one."));
		}

		const TArray<FShaderResourceViewRHIRef> DecoyViews = CreateDecoyViews(RHICmdList);

		RHICmdList.CommitShaderBindingTable(Pipeline.SBT);

		return TraceAndValidate(RHICmdList, Resources, Geometry, EGeometryShape::Grid, OutErrors, &Pipeline);
	}

	// End to end compaction by FRayTracingGeometryManager. Runs in a single render command, so no Tick(), scene render or residency update can interleave.
	static bool RunCompactionManagerFlow_RenderThread(TArray<FString>& OutErrors, TArray<FString>& OutInfo)
	{
		check(IsInRenderingThread());

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
		FRayTracingGeometryManager& Manager = FRayTracingGeometryManager::Get();

		const FResources Resources = CreateResources(RHICmdList);

		FRayTracingGeometryInitializer InitializerA = CreateGeometryInitializer(Resources, EGeometryShape::Grid);
		if (!RHIIsRayTracingGeometryCompactable(InitializerA))
		{
			OutInfo.Add(TEXT("Skipped, the RHI doesn't build the grid geometry with compaction support."));
			return true;
		}

		InitializerA.DebugName = FName("DebugManagerFlowA");
		FRayTracingGeometryInitializer InitializerB = InitializerA;
		InitializerB.DebugName = FName("DebugManagerFlowB");
		FRayTracingGeometryInitializer InitializerC = InitializerA;
		InitializerC.DebugName = FName("DebugManagerFlowC");

		FRayTracingGeometry GeometryA;
		FRayTracingGeometry GeometryB;
		GeometryA.SetInitializer(MoveTemp(InitializerA));
		GeometryB.SetInitializer(MoveTemp(InitializerB));

		// Registers both geometries and requests their builds
		GeometryA.InitResource(RHICmdList);
		GeometryB.InitResource(RHICmdList);

		ON_SCOPE_EXIT
		{
			GeometryA.ReleaseResource();
			GeometryB.ReleaseResource();
		};

		auto ExpectCompacted = [&OutErrors, &Manager](const FRayTracingGeometry& Geometry, bool bExpectCompacted) -> bool
		{
			uint32 RegisteredSize = 0;
			const bool bCompacted = Manager.IsGeometryCompacted(Geometry.GetGeometryHandle(), &RegisteredSize);

			if (bCompacted != bExpectCompacted)
			{
				OutErrors.Add(FString::Printf(TEXT("%s: is expected to be %s."), *Geometry.GetInitializer().DebugName.ToString(), bExpectCompacted ? TEXT("compacted") : TEXT("not compacted")));
				return false;
			}

			if (bCompacted && (RegisteredSize == 0 || RegisteredSize >= Geometry.GetSizeInfo().ResultSize))
			{
				OutErrors.Add(FString::Printf(TEXT("%s: registered size (%u) is expected to be the compacted size, in (0, %llu)."), *Geometry.GetInitializer().DebugName.ToString(), RegisteredSize, Geometry.GetSizeInfo().ResultSize));
				return false;
			}

			return true;
		};

		{
			const FRayTracingGeometry* Geometries[] = { &GeometryA, &GeometryB };
			Manager.ForceBuildIfPending(RHICmdList, Geometries);
		}

		const uint64 AddressBeforeA = ReadGeometryAddress(RHICmdList, GeometryA.GetRHI());

		// B gets a new acceleration structure before its size is read back, so the size recorded for the previous one has to be dropped.
		// Skip: no build request, otherwise a build would record a new size.
		GeometryB.ReleaseRHI();
		GeometryB.CreateRayTracingGeometry(RHICmdList, ERTAccelerationStructureBuildPriority::Skip);

		Manager.FlushCompactionForTest(RHICmdList);

		bool bPassed = ExpectCompacted(GeometryA, true) && ExpectCompacted(GeometryB, false);

		if (ReadGeometryAddress(RHICmdList, GeometryA.GetRHI()) == AddressBeforeA)
		{
			OutErrors.Add(TEXT("DebugManagerFlowA: address is expected to change after compaction."));
			bPassed = false;
		}

		bPassed &= TraceAndValidate(RHICmdList, Resources, GeometryA.GetRHI(), EGeometryShape::Grid, OutErrors);

		{
			GeometryB.RequestBuildIfNeeded(RHICmdList, ERTAccelerationStructureBuildPriority::Normal);

			const FRayTracingGeometry* Geometries[] = { &GeometryB };
			Manager.ForceBuildIfPending(RHICmdList, Geometries);
		}

		Manager.FlushCompactionForTest(RHICmdList);

		bPassed &= ExpectCompacted(GeometryB, true);
		bPassed &= TraceAndValidate(RHICmdList, Resources, GeometryB.GetRHI(), EGeometryShape::Grid, OutErrors);

		if (UE::RHI::RayTracing::AreGeometryBuffersRequiredAfterBuild())
		{
			OutInfo.Add(TEXT("Streamed-out buffers step skipped: this RHI reads the vertex and index buffers after the build, so the manager never streams them out."));
			return bPassed;
		}

		// C's vertex and index buffers are streamed out after its build, like the manager does on this RHI.
		FRayTracingGeometry GeometryC;
		GeometryC.SetInitializer(MoveTemp(InitializerC));
		GeometryC.InitResource(RHICmdList);

		ON_SCOPE_EXIT
		{
			GeometryC.ReleaseResource();
		};

		{
			const FRayTracingGeometry* Geometries[] = { &GeometryC };
			Manager.ForceBuildIfPending(RHICmdList, Geometries);
		}

		{
			FRHIResourceReplaceBatcher Batcher(RHICmdList, 2);
			Batcher.EnqueueReplace(Resources.GridVertexBuffer, nullptr);
			Batcher.EnqueueReplace(Resources.GridIndexBuffer, nullptr);
		}

		Manager.FlushCompactionForTest(RHICmdList);

		bPassed &= ExpectCompacted(GeometryC, true);

		// Only traces inline, which doesn't read the streamed-out buffers: an RHI that supports ray tracing shaders never gets here (see AreGeometryBuffersRequiredAfterBuild)
		bPassed &= TraceAndValidate(RHICmdList, Resources, GeometryC.GetRHI(), EGeometryShape::Grid, OutErrors);

		return bPassed;
	}

	// Runs TestFunction on the render thread and reports its errors and info messages on the calling thread.
	static bool RunOnRenderThread(FAutomationTestBase& Test, TFunction<bool(TArray<FString>& OutErrors, TArray<FString>& OutInfo)> TestFunction)
	{
		bool bTestPassed = false;
		TArray<FString> Errors;
		TArray<FString> Info;

		if (!CanUseRayTracingShaders(GMaxRHIShaderPlatform))
		{
			Info.Add(TEXT("Ray tracing shaders are not available, only the inline ray tracing path is tested."));
		}

		FlushRenderingCommands();

		ENQUEUE_RENDER_COMMAND(FRayTracingTestbed)(
			[&](FRHICommandListImmediate& RHICmdList)
			{
				bTestPassed = TestFunction(Errors, Info);
			});

		FlushRenderingCommands();

		for (const FString& Message : Info)
		{
			Test.AddInfo(Message);
		}

		for (const FString& Error : Errors)
		{
			Test.AddError(Error);
		}

		return bTestPassed && Errors.IsEmpty();
	}
} // namespace UE::RayTracingTestbed

// Dummy shader to test shader compilation and reflection.
class FTestRaygenShader : public FGlobalShader
{
	DECLARE_SHADER_TYPE(FTestRaygenShader, Global);

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
	}

public:

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return ShouldCompileRayTracingShadersForProject(Parameters.Platform) && !IsMetalPlatform(Parameters.Platform);
	}

	static ERayTracingPayloadType GetRayTracingPayloadType(const int32 PermutationId)
	{
		return ERayTracingPayloadType::Minimal;
	}

	FTestRaygenShader() {}
	//virtual ~FTestRaygenShader() {}

	/** Initialization constructor. */
	FTestRaygenShader(const ShaderMetaType::CompiledShaderInitializerType& Initializer)
		: FGlobalShader(Initializer)
	{
		TLAS.Bind(Initializer.ParameterMap, TEXT("TLAS"));
		Rays.Bind(Initializer.ParameterMap, TEXT("Rays"));
		Output.Bind(Initializer.ParameterMap, TEXT("Output"));
	}

	/*bool Serialize(FArchive& Ar)
	{
		bool bShaderHasOutdatedParameters = FGlobalShader::Serialize(Ar);
		Ar << TLAS;
		Ar << Rays;
		Ar << Output;
		return bShaderHasOutdatedParameters;
	}*/

	LAYOUT_FIELD(FShaderResourceParameter, TLAS)   // SRV RaytracingAccelerationStructure
	LAYOUT_FIELD(FShaderResourceParameter, Rays)   // SRV StructuredBuffer<FBasicRayData>
	LAYOUT_FIELD(FShaderResourceParameter, Output) // UAV RWStructuredBuffer<uint>
};

IMPLEMENT_RT_PAYLOAD_TYPE(ERayTracingPayloadType::Minimal, 4);
IMPLEMENT_GLOBAL_SHADER(FTestRaygenShader, "/Engine/Private/RayTracing/RayTracingTest.usf", "TestMainRGS", SF_RayGen);

// HINT: Execute this test via console command in editor: Automation RunTest System.Renderer.RayTracing.BasicRayTracing
bool FRayTracingTestbed::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunBasicRayTracing_RenderThread(OutErrors);
		});
}

// HINT: Automation RunTest System.Renderer.RayTracing.CopyAccelerationStructure
bool FRayTracingCopyAccelerationStructureCloneTest::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunCopyAccelerationStructureClone_RenderThread(OutErrors);
		});
}

bool FRayTracingCopyAccelerationStructureCloneAndUpdateTest::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunCopyAccelerationStructureCloneAndUpdate_RenderThread(OutErrors);
		});
}

// HINT: Automation RunTest System.Renderer.RayTracing.UpdateFromSourceGeometry
bool FRayTracingUpdateFromSourceGeometryTest::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunUpdateFromSourceGeometry_RenderThread(OutErrors);
		});
}

// HINT: Automation RunTest System.Renderer.RayTracing.OpacityMicromaps
bool FRayTracingOpacityMicromapTest::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunOpacityMicromap_RenderThread(OutErrors);
		});
}

bool FRayTracingCopyAccelerationStructureCompactTest::RunTest(const FString& Parameters)
{
	using namespace UE::RayTracingTestbed;

	return RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			const bool bTrianglePassed = RunCopyAccelerationStructureCompact_RenderThread(EGeometryShape::Triangle, OutErrors, OutInfo);
			const bool bGridPassed = RunCopyAccelerationStructureCompact_RenderThread(EGeometryShape::Grid, OutErrors, OutInfo);
			const bool bMultipleBuildsPassed = RunCopyAccelerationStructureCompactMultipleBuilds_RenderThread(OutErrors, OutInfo);
			return bTrianglePassed && bGridPassed && bMultipleBuildsPassed;
		});
}

bool FRayTracingCopyAccelerationStructureCompactPersistentSBTTest::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunCopyAccelerationStructureCompactPersistentSBT_RenderThread(OutErrors, OutInfo);
		});
}

bool FRayTracingCompactionManagerFlowTest::RunTest(const FString& Parameters)
{
	return UE::RayTracingTestbed::RunOnRenderThread(*this, [](TArray<FString>& OutErrors, TArray<FString>& OutInfo)
		{
			return UE::RayTracingTestbed::RunCompactionManagerFlow_RenderThread(OutErrors, OutInfo);
		});
}

#else // !RHI_RAYTRACING

bool FRayTracingTestbed::RunTest(const FString& Parameters)
{
	// Nothing to do when ray tracing is disabled
	return true;
}

bool FRayTracingCopyAccelerationStructureCloneTest::RunTest(const FString& Parameters)
{
	return true;
}

bool FRayTracingCopyAccelerationStructureCloneAndUpdateTest::RunTest(const FString& Parameters)
{
	return true;
}

bool FRayTracingUpdateFromSourceGeometryTest::RunTest(const FString& Parameters)
{
	return true;
}

bool FRayTracingOpacityMicromapTest::RunTest(const FString& Parameters)
{
	return true;
}

bool FRayTracingCopyAccelerationStructureCompactTest::RunTest(const FString& Parameters)
{
	return true;
}

bool FRayTracingCopyAccelerationStructureCompactPersistentSBTTest::RunTest(const FString& Parameters)
{
	return true;
}

bool FRayTracingCompactionManagerFlowTest::RunTest(const FString& Parameters)
{
	return true;
}

#endif // !RHI_RAYTRACING

#endif //WITH_DEV_AUTOMATION_TESTS
