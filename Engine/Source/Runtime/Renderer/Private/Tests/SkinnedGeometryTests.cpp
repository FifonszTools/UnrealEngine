// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "InstanceLODOverrideDefinitions.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "ScenePrivate.h"
#include "SceneSystemTestUtils.h"
#include "SkeletalRenderPublic.h"
#include "SkinnedGeometryShaderParameters.h"
#include "Skinning/SkinnedGeometryReadback.h"
#include "Skinning/SkinningCache.h"
#include "Skinning/SkinningCacheStorage.h"
#include "Skinning/SkinningDynamicMeshBounds.h"
#include "Skinning/SkinningSceneExtension.h"
#include "SkinningCacheDefinitions.h"
#include "StateStream/StateStreamGameInterface.h"

namespace UE::SkinnedGeometryTests
{
	constexpr uint32 NumVertices = 4;
	constexpr uint32 NumReadFloatsPerVertex = UE::SkinnedGeometry::NumReadFloatsPerVertex;
	constexpr uint32 EntryOffset = 8;
	constexpr uint32 LODIndex = 2;
	constexpr uint32 NoEntry = SKINNING_INSTANCE_STATE_ENTRY_OFFSET_MASK;

	uint32 MakeState(uint32 StateLOD, uint32 Offset, bool bIsCurrentPoseHalfOne)
	{
		const uint32 HalfBit = bIsCurrentPoseHalfOne ? SKINNING_INSTANCE_STATE_CURRENT_POSE_HALF : 0u;
		return (StateLOD << INSTANCE_LOD_OVERRIDE_LOD_SHIFT) | HalfBit | Offset;
	}

	uint32 PackTangent(int8 X, int8 Y, int8 Z, int8 W)
	{
		return uint32(uint8(X)) | (uint32(uint8(Y)) << 8) | (uint32(uint8(Z)) << 16) | (uint32(uint8(W)) << 24);
	}

	FVector3f GetPosition(uint32 Half, uint32 Vertex)
	{
		return FVector3f(float(Half * 100 + Vertex), float(Vertex) + 0.5f, -float(Half + 1));
	}

	// Instance 0 is served at LOD 2 from pose half 1, instance 1 has no entry, instance 2 is at LOD 1, instance 3 is not overridden.
	// Each instance holds its state word, then its state index.
	TArray<uint32> MakeInstanceStates()
	{
		const bool bIsCurrentPoseHalfOne = true;
		const bool bIsOtherPoseHalfOne = false;

		return
		{
			MakeState(LODIndex, EntryOffset, bIsCurrentPoseHalfOne), 0,
			MakeState(LODIndex, NoEntry, bIsOtherPoseHalfOne), 1,
			MakeState(1, EntryOffset, bIsOtherPoseHalfOne), 2,
			INSTANCE_LOD_OVERRIDE_NOT_OVERRIDDEN, INSTANCE_LOD_OVERRIDE_NOT_OVERRIDDEN
		};
	}

	TArray<uint32> MakeStorage(uint32 NumPoseBytes)
	{
		const bool bHasHighPrecisionTangents = false;
		const uint32 EntryAddress = EntryOffset * SKINNING_CACHE_ENTRY_ALIGNMENT_BYTES;
		const uint32 TangentsOffset = UE::HLSL::GetSkinningCacheTangentsOffset(NumPoseBytes, bHasHighPrecisionTangents);

		TArray<uint32> Words;
		Words.SetNumZeroed((EntryAddress + 2 * NumPoseBytes) / sizeof(uint32));

		for (uint32 Half = 0; Half < 2; ++Half)
		{
			const uint32 PoseAddress = EntryAddress + Half * NumPoseBytes;
			for (uint32 Vertex = 0; Vertex < NumVertices; ++Vertex)
			{
				const FVector3f Position = GetPosition(Half, Vertex);
				FMemory::Memcpy(&Words[(PoseAddress + Vertex * SKINNING_CACHE_NUM_POSITION_BYTES) / sizeof(uint32)], &Position, sizeof(Position));

				const uint32 TangentWord = (PoseAddress + TangentsOffset + Vertex * SKINNING_CACHE_NUM_TANGENT_BYTES) / sizeof(uint32);
				Words[TangentWord] = PackTangent(127, 0, -127, 0);
				Words[TangentWord + 1] = PackTangent(0, 127, 0, 127);
			}
		}

		return Words;
	}

	TArray<float> ReadOnGPU(TFunction<FSkinnedGeometry(FRDGBuilder&)> MakeGeometry)
	{
		TArray<float> Result;
		ENQUEUE_RENDER_COMMAND(SkinnedGeometryTest)([&Result, &MakeGeometry](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			const FSkinnedGeometry Geometry = MakeGeometry(GraphBuilder);

			const uint32 NumOutputBytes = NumVertices * NumReadFloatsPerVertex * sizeof(float);
			FRDGBufferRef Output = UE::SkinnedGeometry::AddReadPass(GraphBuilder, Geometry, NumVertices);

			FRHIGPUBufferReadback Readback(TEXT("SkinnedGeometryTests.Readback"));
			AddEnqueueCopyPass(GraphBuilder, &Readback, Output, NumOutputBytes);
			GraphBuilder.Execute();

			RHICmdList.SubmitAndBlockUntilGPUIdle();

			const float* Data = static_cast<const float*>(Readback.Lock(NumOutputBytes));
			Result.Append(Data, NumVertices * NumReadFloatsPerVertex);
			Readback.Unlock();
		});
		FlushRenderingCommands();

		return Result;
	}

	FSkinnedGeometry MakeCacheGeometry(FRDGBuilder& GraphBuilder, uint32 InstanceId)
	{
		const bool bHasHighPrecisionTangents = false;
		const uint32 NumPoseBytes = UE::HLSL::GetSkinningCacheNumPoseBytes(NumVertices, bHasHighPrecisionTangents);
		TArray<uint32> InstanceStates = MakeInstanceStates();
		const uint32 NumInstanceStates = uint32(InstanceStates.Num() / 2);

		FSkinnedGeometry Geometry;
		Geometry.Vertices = GraphBuilder.CreateSRV(CreateByteAddressBuffer(GraphBuilder, TEXT("SkinnedGeometryTests.Vertices"), MakeStorage(NumPoseBytes)));
		Geometry.States = GraphBuilder.CreateSRV(CreateByteAddressBuffer(GraphBuilder, TEXT("SkinnedGeometryTests.States"), MoveTemp(InstanceStates)));
		Geometry.InstanceId = InstanceId;
		Geometry.VertexFactoryFlags = UE::HLSL::PackSkinningCacheVertexFactoryFlags(NumPoseBytes, bHasHighPrecisionTangents);
		Geometry.NumInstanceStates = NumInstanceStates;
		Geometry.LODIndex = LODIndex;
		Geometry.Source = FSkinnedGeometry::ESource::SkinningCache;
		return Geometry;
	}

	FRDGBufferRef CreatePositionBuffer(FRDGBuilder& GraphBuilder, const TCHAR* Name, uint32 Half)
	{
		TArray<float> Positions;
		for (uint32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			const FVector3f Position = GetPosition(Half, Vertex);
			Positions.Append({ Position.X, Position.Y, Position.Z });
		}

		return CreateVertexBuffer(GraphBuilder, Name, FRDGBufferDesc::CreateBufferDesc(sizeof(float), Positions.Num()), Positions.GetData(), Positions.Num() * sizeof(float));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSkinnedGeometryReadTest,
	"System.Renderer.SkinnedGeometry.Read",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSkinnedGeometryReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::SkinnedGeometryTests;

	if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5)
	{
		AddInfo(TEXT("Needs an SM5 RHI that executes GPU work."));
		return true;
	}

	const float SkinningCacheSource = float(FSkinnedGeometry::ESource::SkinningCache);
	const float MeshDeformerSource = float(FSkinnedGeometry::ESource::MeshDeformer);
	const float NoSource = float(FSkinnedGeometry::ESource::None);

	{
		const TArray<float> Served = ReadOnGPU([](FRDGBuilder& GraphBuilder)
		{
			return MakeCacheGeometry(GraphBuilder, 0);
		});

		bool bMatches = true;
		for (uint32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			const float* Out = &Served[Vertex * NumReadFloatsPerVertex];
			bMatches &= Out[0] == SkinningCacheSource;
			bMatches &= FVector3f(Out[1], Out[2], Out[3]) == GetPosition(1, Vertex);
			bMatches &= FVector3f(Out[4], Out[5], Out[6]) == GetPosition(0, Vertex);
			bMatches &= FVector3f(Out[7], Out[8], Out[9]) == FVector3f(1.0f, 0.0f, -1.0f);
			bMatches &= FVector4f(Out[10], Out[11], Out[12], Out[13]) == FVector4f(0.0f, 1.0f, 0.0f, 1.0f);
		}

		TestTrue(TEXT("A served entry reads the current half's positions and tangents and the other half's previous positions"), bMatches);
	}

	const auto HasNoSource = [NoSource](const TArray<float>& Output)
	{
		for (uint32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			if (Output[Vertex * NumReadFloatsPerVertex] != NoSource)
			{
				return false;
			}
		}

		return true;
	};

	const TCHAR* const UnservedCases[] =
	{
		TEXT("A state without an entry (budget overflow) has no geometry"),
		TEXT("A state at another LOD has no geometry"),
		TEXT("An instance that is not overridden has no geometry"),
		TEXT("An instance past the instance states has no geometry"),
	};

	for (uint32 Case = 0; Case < UE_ARRAY_COUNT(UnservedCases); ++Case)
	{
		const uint32 InstanceId = Case + 1;
		const TArray<float> Unserved = ReadOnGPU([InstanceId](FRDGBuilder& GraphBuilder)
		{
			return MakeCacheGeometry(GraphBuilder, InstanceId);
		});

		TestTrue(UnservedCases[Case], HasNoSource(Unserved));
	}

	{
		const TArray<float> NoGeometry = ReadOnGPU([](FRDGBuilder& GraphBuilder)
		{
			return FSkinnedGeometry();
		});

		TestTrue(TEXT("Empty geometry reads as no geometry"), HasNoSource(NoGeometry));
	}

	{
		const TArray<float> Deformed = ReadOnGPU([](FRDGBuilder& GraphBuilder)
		{
			FSkinnedGeometry Geometry;
			Geometry.Positions = GraphBuilder.CreateSRV(CreatePositionBuffer(GraphBuilder, TEXT("SkinnedGeometryTests.Positions"), 1), PF_R32_FLOAT);
			Geometry.PreviousPositions = GraphBuilder.CreateSRV(CreatePositionBuffer(GraphBuilder, TEXT("SkinnedGeometryTests.PreviousPositions"), 0), PF_R32_FLOAT);
			Geometry.LODIndex = LODIndex;
			Geometry.Source = FSkinnedGeometry::ESource::MeshDeformer;
			return Geometry;
		});

		bool bMatches = true;
		for (uint32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			const float* Out = &Deformed[Vertex * NumReadFloatsPerVertex];
			bMatches &= Out[0] == MeshDeformerSource;
			bMatches &= FVector3f(Out[1], Out[2], Out[3]) == GetPosition(1, Vertex);
			bMatches &= FVector3f(Out[4], Out[5], Out[6]) == GetPosition(0, Vertex);
			bMatches &= FVector4f(Out[10], Out[11], Out[12], Out[13]) == FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
		}

		TestTrue(TEXT("Mesh deformer geometry reads its position buffers, and no tangents when it writes none"), bMatches);
	}

	return true;
}

namespace UE::SkinnedGeometryTests
{
	alignas(16) static const uint8 RemovedMeshObjectStorage[64] = {};

	const FSkeletalMeshObject* GetRemovedMeshObject()
	{
		return reinterpret_cast<const FSkeletalMeshObject*>(RemovedMeshObjectStorage);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSkinnedGeometryReadbacksRemovedTest,
	"System.Renderer.SkinnedGeometry.Readbacks.Removed",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FSkinnedGeometryReadbacksRemovedTest::RunTest(const FString& Parameters)
{
	using namespace UE::SkinnedGeometryTests;

	int32 NumGeometryReadbacks = 0;
	bool bIsGeometryEmpty = true;
	int32 NumPoseReadbacks = 0;
	bool bIsPoseEmpty = true;

	ENQUEUE_RENDER_COMMAND(SkinnedGeometryReadbacksRemovedTest)([&](FRHICommandListImmediate& RHICmdList)
	{
		const FSkeletalMeshObject* RemovedMeshObject = GetRemovedMeshObject();
		FRDGBuilder GraphBuilder(RHICmdList);

		{
			UE::SkinnedGeometry::FReadbacks Readbacks;
			Readbacks.Request(RemovedMeshObject, [&NumGeometryReadbacks, &bIsGeometryEmpty](UE::SkinnedGeometry::FReadback&& Readback)
			{
				++NumGeometryReadbacks;
				bIsGeometryEmpty &= Readback.Source == FSkinnedGeometry::ESource::None;
				bIsGeometryEmpty &= Readback.Positions.IsEmpty();
			});

			Readbacks.Update(GraphBuilder, [](const FSkeletalMeshObject*)
			{
				return FSkinnedGeometry();
			});
		}

		{
			const bool bUsesVertexStreams = false;
			const bool bIsRecomputeTangentsAvailable = false;
			FSkinningCache Cache(MakeShared<UE::SkinningCache::FStorage>(SKINNING_CACHE_ENTRY_ALIGNMENT_BYTES, 1 << 20), MakeShared<FSkinningDynamicMeshBounds>(), bUsesVertexStreams, bIsRecomputeTangentsAvailable);
			Cache.RequestPoseReadback(RemovedMeshObject, 0, UE::SkinningCache::EUse::Raster, [&NumPoseReadbacks, &bIsPoseEmpty](UE::SkinningCache::FPoseReadback&& Readback)
			{
				++NumPoseReadbacks;
				bIsPoseEmpty &= Readback.RasterLODIndex == INDEX_NONE;
				bIsPoseEmpty &= Readback.RayTracedLODIndex == INDEX_NONE;
				bIsPoseEmpty &= Readback.Positions.IsEmpty();
			});

			const TRefCountPtr<FRDGPooledBuffer> NoTransformBuffer;
			Cache.ReadBackPoses(GraphBuilder, NoTransformBuffer, [](const FSkeletalMeshObject*)
			{
				return FSkinningCache::FPoseReadbackSource();
			});
		}

		GraphBuilder.Execute();
	});
	FlushRenderingCommands();

	TestEqual(TEXT("A geometry readback of a mesh object the scene no longer registers completes once"), NumGeometryReadbacks, 1);
	TestTrue(TEXT("A geometry readback of a mesh object the scene no longer registers has no geometry"), bIsGeometryEmpty);
	TestEqual(TEXT("A pose readback of a mesh object the scene no longer registers completes once"), NumPoseReadbacks, 1);
	TestTrue(TEXT("A pose readback of a mesh object the scene no longer registers has no LODs and no pose"), bIsPoseEmpty);
	return true;
}

#if WITH_EDITOR
namespace
{
	struct FUnrenderedTickReadback
	{
		FVector3f Position = FVector3f::ZeroVector;
		FVector3f PreviousPosition = FVector3f::ZeroVector;
		FSkinnedGeometry::ESource Source = FSkinnedGeometry::ESource::None;
	};
}

static FUnrenderedTickReadback ReadSkinnedGeometryVertex0(UE::Renderer::Tests::FSceneSystemTestWorld& World, const FSkeletalMeshObject& MeshObject)
{
	FUnrenderedTickReadback Result;
	World.ReadRenderThread([&MeshObject, &Result](FScene& Scene)
	{
		FSkinningSceneExtension* Extension = Scene.GetExtensionPtr<FSkinningSceneExtension>();
		if (!Extension)
		{
			return;
		}

		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
		FRDGBuilder GraphBuilder(RHICmdList);
		const FSkinnedGeometry Geometry = Extension->GetSkinnedGeometry(GraphBuilder, MeshObject);
		Result.Source = Geometry.Source;

		if (Geometry.Source != FSkinnedGeometry::ESource::SkinningCache)
		{
			GraphBuilder.Execute();
			return;
		}

		const uint32 NumReadVertices = 1;
		const uint32 NumOutputBytes = NumReadVertices * UE::SkinnedGeometry::NumReadFloatsPerVertex * sizeof(float);
		FRDGBufferRef Output = UE::SkinnedGeometry::AddReadPass(GraphBuilder, Geometry, NumReadVertices);

		FRHIGPUBufferReadback Readback(TEXT("SkinnedGeometryTests.UnrenderedTick"));
		AddEnqueueCopyPass(GraphBuilder, &Readback, Output, NumOutputBytes);
		GraphBuilder.Execute();

		RHICmdList.SubmitAndBlockUntilGPUIdle();

		const float* Data = static_cast<const float*>(Readback.Lock(NumOutputBytes));
		Result.Position = FVector3f(Data[1], Data[2], Data[3]);
		Result.PreviousPosition = FVector3f(Data[4], Data[5], Data[6]);
		Readback.Unlock();
	});
	return Result;
}

static void RunUnrenderedEndFrame(FScene* Scene, const FGameTime& TickTime)
{
	UE::RenderCommandPipe::FSyncScope SyncScope;
	ENQUEUE_SCENE_UPDATE(SkinnedGeometryUnrenderedEndFrame, Scene)([Scene, TickTime](FRHICommandListImmediate& RHICmdList)
	{
		Scene->EndFrame(RHICmdList, TickTime);
	});
	FlushRenderingCommands();
}

static void RunTimedUnrenderedSceneUpdate(FScene* Scene, const FGameTime& TickTime)
{
	UE::RenderCommandPipe::FSyncScope SyncScope;
	ENQUEUE_SCENE_UPDATE(SkinnedGeometryUnrenderedTick, Scene)([Scene, TickTime](FRHICommandListImmediate& RHICmdList)
	{
		Scene->UpdateAllPrimitiveSceneInfos(RHICmdList, &TickTime);
	});
	FlushRenderingCommands();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSkinnedGeometryUnrenderedTickTest,
	"System.Renderer.SkinnedGeometry.UnrenderedTick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FSkinnedGeometryUnrenderedTickTest::RunTest(const FString& Parameters)
{
	if (!UE::Renderer::Tests::CanRunSceneSystemTests(*this))
	{
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EditorMeshes/SkeletalMesh/DefaultSkeletalMesh.DefaultSkeletalMesh"));
	if (!TestNotNull(TEXT("Default skeletal mesh is available"), SkeletalMesh))
	{
		return false;
	}

	UE::Renderer::Tests::FSceneSystemTestWorld World(*this, EWorldType::GamePreview);
	if (!World.IsValid())
	{
		return false;
	}

	if (!UE::SkinningCache::IsEnabled(World.GetScene().GetShaderPlatform()))
	{
		AddInfo(TEXT("Skinning cache is disabled for this shader platform."));
		return true;
	}

	UWorld* TestWorld = World.GetWorld();
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(TestWorld, NAME_None, RF_Transient);
	Component->SetMobility(EComponentMobility::Movable);
	Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Component->SetCanEverAffectNavigation(false);
	Component->SkinCacheUsage.Init(ESkinCacheUsage::Enabled, SkeletalMesh->GetLODNum());
	Component->SetSkinnedAssetAndUpdate(SkeletalMesh);
	Component->RegisterComponentWithWorld(TestWorld);

	const FSkeletalMeshObject* MeshObject = Component->GetMeshObject();
	if (!TestNotNull(TEXT("The skeletal mesh has a render object"), MeshObject))
	{
		return false;
	}

	World.UpdateScene();
	const FUnrenderedTickReadback Untimed = ReadSkinnedGeometryVertex0(World, *MeshObject);
	TestNotEqual(TEXT("An untimed scene update does not serve the skinning cache"), Untimed.Source, FSkinnedGeometry::ESource::SkinningCache);

	FScene* Scene = &World.GetScene();
	RunUnrenderedEndFrame(Scene, FGameTime::CreateUndilated(1.0, 0.016f));

	const FUnrenderedTickReadback FirstTick = ReadSkinnedGeometryVertex0(World, *MeshObject);
	TestEqual(TEXT("EndFrame on an unrendered tick serves the skinning cache"), FirstTick.Source, FSkinnedGeometry::ESource::SkinningCache);
	TestFalse(TEXT("First unrendered tick writes finite vertex positions"), FirstTick.Position.ContainsNaN());

	const FVector BoneOffset(10.0, 20.0, 30.0);
	TArray<FTransform>& EditableTransforms = Component->GetEditableComponentSpaceTransforms();
	EditableTransforms = Component->GetComponentSpaceTransforms();
	for (FTransform& BoneTransform : EditableTransforms)
	{
		BoneTransform.AddToTranslation(BoneOffset);
	}

	Component->ApplyEditedComponentSpaceTransforms();
	TestWorld->SendAllEndOfFrameUpdates();

	RunTimedUnrenderedSceneUpdate(Scene, FGameTime::CreateUndilated(2.0, 0.016f));

	const FUnrenderedTickReadback SecondTick = ReadSkinnedGeometryVertex0(World, *MeshObject);
	const FVector3f ExpectedPosition = FirstTick.Position + FVector3f(BoneOffset);
	TestEqual(TEXT("Second timed unrendered scene update serves the skinning cache"), SecondTick.Source, FSkinnedGeometry::ESource::SkinningCache);
	TestTrue(TEXT("Second timed unrendered tick updates GPU skinned vertex position to the new pose"), SecondTick.Position.Equals(ExpectedPosition, 1.0e-2f));
	TestTrue(TEXT("Second timed unrendered tick preserves the prior tick pose as previous position"), SecondTick.PreviousPosition.Equals(FirstTick.Position, 1.0e-2f));

	Component->DestroyComponent();
	return true;
}
#endif

#endif
