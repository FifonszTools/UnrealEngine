// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "EngineModule.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "GPUScene.h"
#include "HAL/IConsoleManager.h"
#include "InstanceDataSceneProxy.h"
#include "InstanceUniformShaderParameters.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MaterialShared.h"
#include "PrimitiveSceneDesc.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneInfoData.h"
#include "PrimitiveSceneProxy.h"
#include "PrimitiveSceneProxyDesc.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "ScenePrivate.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UnifiedBuffer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::Renderer::Private::GPUSceneReservedResourceTests
{

// Builds a proxy without a component, so GetUsedMaterials must not reach the base implementation's check(Component).
struct FTestProxyDesc : public FPrimitiveSceneProxyDesc
{
	FCustomPrimitiveData TestCustomPrimitiveData;

	FTestProxyDesc()
	{
		CustomPrimitiveData = &TestCustomPrimitiveData;
		Mobility = EComponentMobility::Movable;
		bIsVisible = true;
	}

	virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override
	{
	}
};

// Has instance data buffers. GPU-only instance data is like a GPU-driven instanced skinned mesh's: GPU Scene allocates its instance
// and payload slots but never uploads them. CPU instance data is uploaded from the buffers, like an instanced static mesh's.
class FInstancesSceneProxy : public FPrimitiveSceneProxy
{
public:
	FInstancesSceneProxy(const FPrimitiveSceneProxyDesc& InDesc, int32 NumInstances, bool bInstanceDataIsGPUOnly)
		: FPrimitiveSceneProxy(InDesc)
		, InstanceSceneDataBuffers(bInstanceDataIsGPUOnly)
	{
		constexpr int32 NumCustomDataFloats = 4;

		FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(this));
		FInstanceSceneDataBuffers::FWriteView ProxyData = InstanceSceneDataBuffers.BeginWriteAccess(AccessTag);
		InstanceSceneDataBuffers.SetPrimitiveLocalToWorld(FMatrix::Identity, AccessTag);
		if (bInstanceDataIsGPUOnly)
		{
			ProxyData.NumInstancesGPUOnly = NumInstances;
		}
		else
		{
			ProxyData.InstanceToPrimitiveRelative.Init(FRenderTransform::Identity, NumInstances);
			ProxyData.InstanceCustomData.Init(0.0f, NumInstances * NumCustomDataFloats);
		}
		// Custom data gives the primitive a payload allocation.
		ProxyData.NumCustomDataFloats = NumCustomDataFloats;
		ProxyData.Flags.bHasPerInstanceCustomData = true;
		ProxyData.InstanceLocalBounds.Add(FRenderBounds(FVector3f(-1.0f), FVector3f(1.0f)));
		InstanceSceneDataBuffers.EndWriteAccess(AccessTag);
		InstanceSceneDataBuffers.ValidateData();

		SetupInstanceSceneDataBuffers(&InstanceSceneDataBuffers);
	}

	virtual SIZE_T GetTypeHash() const override
	{
		static size_t UniquePointer;
		return reinterpret_cast<size_t>(&UniquePointer);
	}

	virtual uint32 GetMemoryFootprint() const override
	{
		return sizeof(*this);
	}

	virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
	{
		return FPrimitiveViewRelevance();
	}

private:
	FInstanceSceneDataBuffers InstanceSceneDataBuffers;
};

// Has no instance data buffers, like a single skinned mesh: one instance and no sparse instance data.
class FSingleInstanceSceneProxy : public FPrimitiveSceneProxy
{
public:
	explicit FSingleInstanceSceneProxy(const FPrimitiveSceneProxyDesc& InDesc)
		: FPrimitiveSceneProxy(InDesc)
	{
	}

	virtual SIZE_T GetTypeHash() const override
	{
		static size_t UniquePointer;
		return reinterpret_cast<size_t>(&UniquePointer);
	}

	virtual uint32 GetMemoryFootprint() const override
	{
		return sizeof(*this);
	}

	virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
	{
		return FPrimitiveViewRelevance();
	}
};

struct FTestPrimitive
{
	FTestProxyDesc ProxyDesc;
	FPrimitiveSceneInfoData SceneData;
	FPrimitiveSceneDesc SceneDesc;
	FPrimitiveSceneProxy* Proxy = nullptr;
};

struct FAllocation
{
	uint32 InstanceOffset = 0;
	uint32 NumInstances = 0;
	uint32 PayloadOffset = 0;
	uint32 NumPayloadFloat4s = 0;
};

// Instance data index of (InstanceId, ArrayIndex). The SOA layout is a single tile spanning the whole buffer.
static uint32 GetInstanceDataIndex(uint32 InstanceId, uint32 ArrayIndex, uint32 TileSizeLog2)
{
	const uint32 NumArrays = FInstanceSceneShaderData::GetDataStrideInFloat4s();
	return (((InstanceId >> TileSizeLog2) * NumArrays + ArrayIndex) << TileSizeLog2) + (InstanceId & ((1u << TileSizeLog2) - 1u));
}

// Derived from the buffer rather than FGPUScene internals: the tiled layout always lives in a reserved buffer and uses the cvar tile size,
// the SOA layout has one array per float4 of instance data, each as long as the buffer reserve.
static uint32 GetInstanceDataTileSizeLog2(const FGPUScene& GPUScene)
{
	const FRDGBufferDesc& Desc = GPUScene.InstanceSceneDataBuffer->Desc;
	if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ReservedResource))
	{
		return uint32(FMath::Max(0, IConsoleManager::Get().FindConsoleVariable(TEXT("r.GPUScene.InstanceDataTileSizeLog2"))->GetInt()));
	}
	return FMath::FloorLog2(Desc.NumElements / FInstanceSceneShaderData::GetDataStrideInFloat4s());
}

// Calls Func(BufferOffset, PackedOffset, Count) for each contiguous run of one array within one tile. The packed layout is [Array][Instance].
template<typename FuncType>
static void ForEachInstanceDataRun(const FAllocation& Allocation, uint32 TileSizeLog2, FuncType&& Func)
{
	const uint32 NumArrays = FInstanceSceneShaderData::GetDataStrideInFloat4s();
	const uint32 TileSize = 1u << TileSizeLog2;
	for (uint32 Index = 0; Index < Allocation.NumInstances;)
	{
		const uint32 InstanceId = Allocation.InstanceOffset + Index;
		const uint32 Count = FMath::Min(TileSize - (InstanceId & (TileSize - 1u)), Allocation.NumInstances - Index);
		for (uint32 ArrayIndex = 0; ArrayIndex < NumArrays; ++ArrayIndex)
		{
			Func(GetInstanceDataIndex(InstanceId, ArrayIndex, TileSizeLog2), ArrayIndex * Allocation.NumInstances + Index, Count);
		}
		Index += Count;
	}
}

static TArray<FVector4f> MakePattern(uint32 NumFloat4s, float Seed)
{
	// Small integers are exact in float and cannot be confused with zeroed or cleared memory.
	TArray<FVector4f> Pattern;
	Pattern.SetNumUninitialized(NumFloat4s);
	for (uint32 Index = 0; Index < NumFloat4s; ++Index)
	{
		const float Base = Seed + float(Index * 4);
		Pattern[Index] = FVector4f(Base, Base + 1.0f, Base + 2.0f, Base + 3.0f);
	}
	return Pattern;
}

static void WriteGPUSceneData(FScene* Scene, const FAllocation& Allocation, TArray<FVector4f> InstancePattern, TArray<FVector4f> PayloadPattern)
{
	ENQUEUE_RENDER_COMMAND(GPUSceneReservedResourceTestWrite)(
		[Scene, Allocation, InstancePattern = MoveTemp(InstancePattern), PayloadPattern = MoveTemp(PayloadPattern)](FRHICommandListImmediate& RHICmdList)
		{
			FGPUScene& GPUScene = Scene->GPUScene;
			FRDGBuilder GraphBuilder(RHICmdList);

			FRDGBuffer* InstanceBuffer = GraphBuilder.RegisterExternalBuffer(GPUScene.InstanceSceneDataBuffer);
			FRDGBuffer* InstanceSource = CreateStructuredBuffer(GraphBuilder, TEXT("GPUSceneReservedResourceTest.InstancePattern"), InstancePattern);
			ForEachInstanceDataRun(Allocation, GetInstanceDataTileSizeLog2(GPUScene),
				[&GraphBuilder, InstanceBuffer, InstanceSource](uint32 BufferOffset, uint32 PackedOffset, uint32 Count)
				{
					MemcpyResource(GraphBuilder, InstanceBuffer, InstanceSource, FMemcpyResourceParams{ Count, PackedOffset, BufferOffset });
				});

			if (!PayloadPattern.IsEmpty())
			{
				FRDGBuffer* PayloadSource = CreateStructuredBuffer(GraphBuilder, TEXT("GPUSceneReservedResourceTest.PayloadPattern"), PayloadPattern);
				MemcpyResource(GraphBuilder, GraphBuilder.RegisterExternalBuffer(GPUScene.InstancePayloadDataBuffer), PayloadSource,
					FMemcpyResourceParams{ uint32(PayloadPattern.Num()), 0, Allocation.PayloadOffset });
			}

			GraphBuilder.Execute();
		});
	FlushRenderingCommands();
}

static void ReadGPUSceneData(FScene* Scene, const FAllocation& Allocation, TArray<FVector4f>& OutInstanceData, TArray<FVector4f>& OutPayloadData)
{
	const uint32 NumInstanceFloat4s = Allocation.NumInstances * FInstanceSceneShaderData::GetDataStrideInFloat4s();
	OutInstanceData.SetNumZeroed(NumInstanceFloat4s);
	OutPayloadData.SetNumZeroed(Allocation.NumPayloadFloat4s);

	ENQUEUE_RENDER_COMMAND(GPUSceneReservedResourceTestRead)(
		[Scene, Allocation, NumInstanceFloat4s, &OutInstanceData, &OutPayloadData](FRHICommandListImmediate& RHICmdList)
		{
			FGPUScene& GPUScene = Scene->GPUScene;
			FRDGBuilder GraphBuilder(RHICmdList);
			FRHIGPUBufferReadback InstanceReadback(TEXT("GPUSceneReservedResourceTest.InstanceReadback"));
			FRHIGPUBufferReadback PayloadReadback(TEXT("GPUSceneReservedResourceTest.PayloadReadback"));

			FRDGBuffer* InstanceBuffer = GraphBuilder.RegisterExternalBuffer(GPUScene.InstanceSceneDataBuffer);
			// AddEnqueueCopyPass copies from the packed buffers, so they must be created with SourceCopy.
			FRDGBufferDesc PackedInstancesDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), NumInstanceFloat4s);
			PackedInstancesDesc.Usage |= EBufferUsageFlags::SourceCopy;
			FRDGBuffer* PackedInstances = GraphBuilder.CreateBuffer(PackedInstancesDesc, TEXT("GPUSceneReservedResourceTest.PackedInstances"));
			ForEachInstanceDataRun(Allocation, GetInstanceDataTileSizeLog2(GPUScene),
				[&GraphBuilder, InstanceBuffer, PackedInstances](uint32 BufferOffset, uint32 PackedOffset, uint32 Count)
				{
					MemcpyResource(GraphBuilder, PackedInstances, InstanceBuffer, FMemcpyResourceParams{ Count, BufferOffset, PackedOffset });
				});
			AddEnqueueCopyPass(GraphBuilder, &InstanceReadback, PackedInstances, NumInstanceFloat4s * sizeof(FVector4f));

			if (Allocation.NumPayloadFloat4s > 0)
			{
				FRDGBufferDesc PackedPayloadDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), Allocation.NumPayloadFloat4s);
				PackedPayloadDesc.Usage |= EBufferUsageFlags::SourceCopy;
				FRDGBuffer* PackedPayload = GraphBuilder.CreateBuffer(PackedPayloadDesc, TEXT("GPUSceneReservedResourceTest.PackedPayload"));
				MemcpyResource(GraphBuilder, PackedPayload, GraphBuilder.RegisterExternalBuffer(GPUScene.InstancePayloadDataBuffer),
					FMemcpyResourceParams{ Allocation.NumPayloadFloat4s, Allocation.PayloadOffset, 0 });
				AddEnqueueCopyPass(GraphBuilder, &PayloadReadback, PackedPayload, Allocation.NumPayloadFloat4s * sizeof(FVector4f));
			}

			GraphBuilder.Execute();
			RHICmdList.SubmitAndBlockUntilGPUIdle();

			FMemory::Memcpy(OutInstanceData.GetData(), InstanceReadback.Lock(NumInstanceFloat4s * sizeof(FVector4f)), NumInstanceFloat4s * sizeof(FVector4f));
			InstanceReadback.Unlock();
			if (Allocation.NumPayloadFloat4s > 0)
			{
				FMemory::Memcpy(OutPayloadData.GetData(), PayloadReadback.Lock(Allocation.NumPayloadFloat4s * sizeof(FVector4f)), Allocation.NumPayloadFloat4s * sizeof(FVector4f));
				PayloadReadback.Unlock();
			}
		});
	FlushRenderingCommands();
}

// Tagged SetByTemp writes, unset on destruction so the original value and set-by priority come back. A value set from the interactive
// console outranks SetByTemp, so it is overwritten at console priority and written back.
class FCVarOverrides
{
public:
	explicit FCVarOverrides(FAutomationTestBase& InTest)
		: Test(InTest)
	{
	}

	~FCVarOverrides()
	{
		for (const FOverride& Override : Overrides)
		{
			if (Override.OriginalSetBy > ECVF_SetByTemp)
			{
				Override.CVar->Set(Override.OriginalValue, Override.OriginalSetBy);
			}
			else
			{
				Override.CVar->Unset(ECVF_SetByTemp, Tag);
			}
		}
		FlushRenderingCommands();
	}

	void Set(const TCHAR* Name, int32 Value)
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		if (!Test.TestNotNull(FString::Printf(TEXT("%s exists"), Name), CVar))
		{
			return;
		}
		const FOverride* Override = Overrides.FindByPredicate([CVar](const FOverride& Entry) { return Entry.CVar == CVar; });
		if (!Override)
		{
			Override = &Overrides.Add_GetRef(FOverride{ CVar, CVar->GetInt(), EConsoleVariableFlags(CVar->GetFlags() & ECVF_SetByMask) });
		}
		if (Override->OriginalSetBy > ECVF_SetByTemp)
		{
			CVar->Set(Value, Override->OriginalSetBy);
		}
		else
		{
			CVar->Set(Value, ECVF_SetByTemp, Tag);
		}
		Test.TestEqual(FString::Printf(TEXT("%s accepted %d"), Name, Value), CVar->GetInt(), Value);
	}

private:
	struct FOverride
	{
		IConsoleVariable* CVar = nullptr;
		int32 OriginalValue = 0;
		EConsoleVariableFlags OriginalSetBy = ECVF_SetByConstructor;
	};

	FAutomationTestBase& Test;
	TArray<FOverride> Overrides;
	const FName Tag = FName(TEXT("GPUSceneReservedResourceTest"));
};

// A new world, so a new FGPUScene, with GPU-only instance primitives added and removed without components.
class FTestScene
{
public:
	FTestScene()
		: World(NewObject<UWorld>(GetTransientPackage(), NAME_None, RF_Transient))
	{
		World->WorldType = EWorldType::EditorPreview;

		// The scene alone: no world system is created or enabled.
		const bool bWithWorldSystem = false;
		World->InitializeNewWorld(UWorld::InitializationValues()
			.AllowAudioPlayback(bWithWorldSystem)
			.CreatePhysicsScene(bWithWorldSystem)
			.CreateNavigation(bWithWorldSystem)
			.CreateAISystem(bWithWorldSystem)
			.ShouldSimulatePhysics(bWithWorldSystem)
			.CreateFXSystem(bWithWorldSystem)
			.SetTransactional(bWithWorldSystem));
		Scene = World->Scene ? World->Scene->GetRenderScene() : nullptr;
	}

	~FTestScene()
	{
		if (Scene)
		{
			for (const TUniquePtr<FTestPrimitive>& Primitive : Primitives)
			{
				if (Primitive->Proxy)
				{
					UE::StateStream::Primitive::ReleaseSceneProxy(&Primitive->SceneDesc);
				}
			}
			FlushRenderingCommands();
		}

		World->CleanupWorld();
		if (World->Scene)
		{
			World->Scene->Release();
			World->Scene = nullptr;
		}
		FlushRenderingCommands();
	}

	FScene* GetScene() const
	{
		return Scene;
	}

	FTestPrimitive* AddPrimitive(int32 NumInstances)
	{
		TUniquePtr<FTestPrimitive>& Primitive = Primitives.Add_GetRef(MakeUnique<FTestPrimitive>());
		Primitive->ProxyDesc.Scene = Scene;
		Primitive->Proxy = new FInstancesSceneProxy(Primitive->ProxyDesc, NumInstances, /*bInstanceDataIsGPUOnly=*/true);
		AddToScene(*Primitive);
		return Primitive.Get();
	}

	FTestPrimitive* AddCPUInstancesPrimitive(int32 NumInstances)
	{
		TUniquePtr<FTestPrimitive>& Primitive = Primitives.Add_GetRef(MakeUnique<FTestPrimitive>());
		Primitive->ProxyDesc.Scene = Scene;
		Primitive->Proxy = new FInstancesSceneProxy(Primitive->ProxyDesc, NumInstances, /*bInstanceDataIsGPUOnly=*/false);
		AddToScene(*Primitive);
		return Primitive.Get();
	}

	FTestPrimitive* AddSingleInstancePrimitive()
	{
		TUniquePtr<FTestPrimitive>& Primitive = Primitives.Add_GetRef(MakeUnique<FTestPrimitive>());
		Primitive->ProxyDesc.Scene = Scene;
		Primitive->Proxy = new FSingleInstanceSceneProxy(Primitive->ProxyDesc);
		AddToScene(*Primitive);
		return Primitive.Get();
	}

	/** Adds a single instance primitive whose proxy build updates the static draw lists of materials, synchronized with the render thread, as
	 *  a proxy's constructor setting a missing material usage flag does in the editor (FMaterialUpdateContext) */
	FTestPrimitive* AddMaterialUpdatePrimitive()
	{
		FTestPrimitive* Primitive = Primitives.Add_GetRef(MakeUnique<FTestPrimitive>()).Get();
		Primitive->ProxyDesc.Scene = Scene;
		InitSceneDesc(*Primitive);
		UE::StateStream::Primitive::CreateSceneProxy(World.Get(), &Primitive->SceneDesc, [Primitive](FPrimitiveSceneDesc*)
		{
			GetRendererModule().UpdateStaticDrawListsForMaterials(TArray<const FMaterial*>());
			FlushRenderingCommands();
			Primitive->Proxy = new FSingleInstanceSceneProxy(Primitive->ProxyDesc);
			Primitive->SceneData.SceneProxy = Primitive->Proxy;
			return Primitive->Proxy;
		});
		return Primitive;
	}

	/** Adds a single instance primitive whose proxy its producer builds (CreateSceneProxy with a build function) */
	FTestPrimitive* AddProducerBuiltPrimitive()
	{
		FTestPrimitive* Primitive = Primitives.Add_GetRef(MakeUnique<FTestPrimitive>()).Get();
		Primitive->ProxyDesc.Scene = Scene;
		InitSceneDesc(*Primitive);
		UE::StateStream::Primitive::CreateSceneProxy(World.Get(), &Primitive->SceneDesc, [Primitive](FPrimitiveSceneDesc*)
		{
			Primitive->Proxy = new FSingleInstanceSceneProxy(Primitive->ProxyDesc);
			Primitive->SceneData.SceneProxy = Primitive->Proxy;
			return Primitive->Proxy;
		});
		return Primitive;
	}

	void RemovePrimitive(FTestPrimitive* Primitive)
	{
		UE::StateStream::Primitive::ReleaseSceneProxy(&Primitive->SceneDesc);
		Primitive->Proxy = nullptr;
	}

	/** Removes the primitive through its scene data alone, as the batching producers (Mass, FastGeo) do */
	void RemoveSceneData(FTestPrimitive* Primitive)
	{
		UE::StateStream::Primitive::ReleaseSceneProxy(&Primitive->SceneData);
		Primitive->Proxy = nullptr;
	}

	/** Runs one scene update, which applies the primitive updates written to the stream before it. */
	void Process()
	{
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(GPUSceneReservedResourceTestProcessScene, Scene)(
			[Scene = Scene](FRHICommandListImmediate& RHICmdList)
			{
				Scene->StartFrame();
				FRDGBuilder GraphBuilder(RHICmdList);
				SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
				Scene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
				GraphBuilder.Execute();
			});
		FlushRenderingCommands();
	}

	FAllocation GetAllocation(const FTestPrimitive* Primitive) const
	{
		FAllocation Result;
		ENQUEUE_RENDER_COMMAND(GPUSceneReservedResourceTestGetAllocation)(
			[Scene = Scene, Proxy = Primitive->Proxy, &Result](FRHICommandListImmediate& RHICmdList)
			{
				const FInstanceDataAllocation& Allocation = Scene->PrimitiveData.InstanceDataAllocations.GetReadView()[Proxy->GetPrimitiveSceneInfo()->GetPersistentIndex()];
				Result.InstanceOffset = uint32(Allocation.InstanceSceneDataOffset);
				Result.NumInstances = uint32(Allocation.NumInstanceSceneDataEntries);
				Result.PayloadOffset = uint32(Allocation.InstancePayloadDataOffset);
				Result.NumPayloadFloat4s = Allocation.NumInstanceSceneDataEntries * Allocation.InstancePayloadDataStride;
			});
		FlushRenderingCommands();
		return Result;
	}

private:
	// The scene owns the proxy once added; the descs must outlive its removal.
	void AddToScene(FTestPrimitive& Primitive)
	{
		Primitive.SceneData.SceneProxy = Primitive.Proxy;
		Primitive.SceneDesc.SceneProxy = Primitive.Proxy;
		InitSceneDesc(Primitive);
		UE::StateStream::Primitive::CreateSceneProxy(World.Get(), &Primitive.SceneDesc);
	}

	// Everything of the scene desc but its proxy.
	void InitSceneDesc(FTestPrimitive& Primitive)
	{
		const FBoxSphereBounds Bounds(FVector::ZeroVector, FVector(100.0), 100.0);
		Primitive.SceneDesc.ProxyDesc = &Primitive.ProxyDesc;
		Primitive.SceneDesc.PrimitiveSceneData = &Primitive.SceneData;
		Primitive.SceneDesc.Bounds = Bounds;
		Primitive.SceneDesc.LocalBounds = Bounds;
		Primitive.SceneDesc.RenderMatrix = FMatrix::Identity;
		Primitive.SceneDesc.AttachmentRootPosition = Bounds.Origin;
		Primitive.SceneDesc.Mobility = EComponentMobility::Movable;
	}

	TStrongObjectPtr<UWorld> World;
	FScene* Scene = nullptr;
	TArray<TUniquePtr<FTestPrimitive>> Primitives;
};

static void TestData(FAutomationTestBase& Test, const FString& What, const TArray<FVector4f>& Actual, const TArray<FVector4f>& Expected)
{
	if (!Test.TestEqual(FString::Printf(TEXT("%s: float4 count"), *What), Actual.Num(), Expected.Num()))
	{
		return;
	}

	int32 NumMismatches = 0;
	int32 FirstMismatch = INDEX_NONE;
	for (int32 Index = 0; Index < Expected.Num(); ++Index)
	{
		if (Actual[Index] != Expected[Index])
		{
			if (FirstMismatch == INDEX_NONE)
			{
				FirstMismatch = Index;
			}
			++NumMismatches;
		}
	}
	if (NumMismatches > 0)
	{
		Test.AddError(FString::Printf(TEXT("%s: %d of %d float4s differ, first at %d: got (%s) expected (%s)"), *What, NumMismatches, Expected.Num(), FirstMismatch,
			*Actual[FirstMismatch].ToString(), *Expected[FirstMismatch].ToString()));
	}
}

static bool CanTestGPUScene(FAutomationTestBase& Test)
{
	const bool bCanRender = GIsRHIInitialized && GDynamicRHI && !GUsingNullRHI && FApp::CanEverRender();
	if (!bCanRender)
	{
		Test.AddInfo(TEXT("Skipped: GPU Scene buffers require rendering and a non-null RHI."));
	}
	return bCanRender;
}

} // namespace UE::Renderer::Private::GPUSceneReservedResourceTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneMaterialUpdateInProxyBuildTest,
	"System.Renderer.GPUScene.StateStream.MaterialUpdateInProxyBuild",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FGPUSceneMaterialUpdateInProxyBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Private::GPUSceneReservedResourceTests;

	if (!CanTestGPUScene(*this))
	{
		return true;
	}

	FTestScene TestScene;
	FScene* Scene = TestScene.GetScene();
	if (!TestNotNull(TEXT("Initialized world has a real renderer scene"), Scene))
	{
		return false;
	}

	// The material update inside the build seals no tick: the entity, its proxy and the add command reach the next update together. A seal
	// there would publish the entity alone (the entity creation scope ensures), the consumer's create command check would fire, and the
	// primitive would never be added.
	FTestPrimitive* Primitive = TestScene.AddMaterialUpdatePrimitive();
	if (!TestNotNull(TEXT("The build that updated the material draw lists returned its proxy"), Primitive->Proxy))
	{
		return false;
	}
	TestScene.Process();

	bool bIsAdded = false;
	ENQUEUE_RENDER_COMMAND(GPUSceneMaterialUpdateTestQuery)(
		[Proxy = Primitive->Proxy, &bIsAdded](FRHICommandListImmediate& RHICmdList)
		{
			bIsAdded = Proxy->GetPrimitiveSceneInfo()->GetSceneDataId().IsValid();
		});
	FlushRenderingCommands();
	TestTrue(TEXT("A primitive whose proxy build updated the material draw lists is added to the scene"), bIsAdded);

	TestScene.RemovePrimitive(Primitive);
	TestScene.Process();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneReleaseDecrementsAttachmentCounterTest,
	"System.Renderer.GPUScene.StateStream.ReleaseDecrementsAttachmentCounter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FGPUSceneReleaseDecrementsAttachmentCounterTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Private::GPUSceneReservedResourceTests;

	if (!CanTestGPUScene(*this))
	{
		return true;
	}

	FTestScene TestScene;
	if (!TestNotNull(TEXT("Initialized world has a real renderer scene"), TestScene.GetScene()))
	{
		return false;
	}

	// Each add counts its primitive attached and each removal's command uncounts it, whichever way the primitive was added and removed: an
	// owner waiting for the count to drop before freeing its scene data must not wait forever.
	FTestPrimitive* SceneTaken = TestScene.AddSingleInstancePrimitive();
	FTestPrimitive* ProducerBuilt = TestScene.AddProducerBuiltPrimitive();
	FTestPrimitive* RemovedBySceneData = TestScene.AddProducerBuiltPrimitive();
	TestScene.Process();
	TestEqual(TEXT("A primitive added with its proxy set is attached"), SceneTaken->SceneData.AttachmentCounter.GetValue(), 1);
	TestEqual(TEXT("A primitive its producer built a proxy for is attached"), ProducerBuilt->SceneData.AttachmentCounter.GetValue(), 1);
	TestEqual(TEXT("A primitive to remove through its scene data is attached"), RemovedBySceneData->SceneData.AttachmentCounter.GetValue(), 1);

	// The remove commands alone uncount them, before any scene update consumes the releases.
	TestScene.RemovePrimitive(SceneTaken);
	TestScene.RemovePrimitive(ProducerBuilt);
	TestScene.RemoveSceneData(RemovedBySceneData);
	FlushRenderingCommands();
	TestEqual(TEXT("Removing a primitive added with its proxy set detaches it"), SceneTaken->SceneData.AttachmentCounter.GetValue(), 0);
	TestEqual(TEXT("Removing a primitive its producer built a proxy for detaches it"), ProducerBuilt->SceneData.AttachmentCounter.GetValue(), 0);
	TestEqual(TEXT("Removing a primitive through its scene data detaches it"), RemovedBySceneData->SceneData.AttachmentCounter.GetValue(), 0);
	TestScene.Process();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneReservedResourceSwitchPreservesGPUOnlyInstancesTest,
	"System.Renderer.GPUScene.ReservedResourceSwitchPreservesGPUOnlyInstances",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FGPUSceneReservedResourceSwitchPreservesGPUOnlyInstancesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Private::GPUSceneReservedResourceTests;

	if (!CanTestGPUScene(*this))
	{
		return true;
	}
	if (!GRHIGlobals.ReservedResources.Supported)
	{
		AddInfo(TEXT("Skipped: the RHI does not support reserved resources."));
		return true;
	}

	FCVarOverrides CVars(*this);
	CVars.Set(TEXT("r.GPUScene.UseReservedResources"), 1);
	CVars.Set(TEXT("r.GPUScene.InstanceDataTileSizeLog2"), 12);
	CVars.Set(TEXT("r.GPUScene.UploadEveryFrame"), 0);
	FlushRenderingCommands();

	// A new FGPUScene starts with the one-way reserved resource latch unset.
	FTestScene TestScene;
	FScene* Scene = TestScene.GetScene();
	if (!TestNotNull(TEXT("Initialized world has a real renderer scene"), Scene))
	{
		return false;
	}

	auto TestBuffersReserved = [this, Scene](const TCHAR* What, bool bExpectReserved)
	{
		bool bInstanceReserved = false;
		bool bPayloadReserved = false;
		ENQUEUE_RENDER_COMMAND(GPUSceneReservedResourceTestQueryBuffers)(
			[Scene, &bInstanceReserved, &bPayloadReserved](FRHICommandListImmediate& RHICmdList)
			{
				bInstanceReserved = EnumHasAnyFlags(Scene->GPUScene.InstanceSceneDataBuffer->Desc.Usage, EBufferUsageFlags::ReservedResource);
				bPayloadReserved = EnumHasAnyFlags(Scene->GPUScene.InstancePayloadDataBuffer->Desc.Usage, EBufferUsageFlags::ReservedResource);
			});
		FlushRenderingCommands();
		// Without this the preservation checks below would pass trivially.
		TestEqual(FString::Printf(TEXT("%s: instance data buffer is reserved"), What), bInstanceReserved, bExpectReserved);
		TestEqual(FString::Printf(TEXT("%s: payload data buffer is reserved"), What), bPayloadReserved, bExpectReserved);
	};

	FTestPrimitive* Preserved = TestScene.AddPrimitive(64);
	TestScene.Process();
	TestBuffersReserved(TEXT("Below the reserved threshold"), false);

	const FAllocation PreservedAllocation = TestScene.GetAllocation(Preserved);
	if (!TestTrue(TEXT("GPU-only primitive has instance and payload slots"), PreservedAllocation.NumInstances == 64 && PreservedAllocation.NumPayloadFloat4s > 0))
	{
		return false;
	}
	const TArray<FVector4f> InstancePattern = MakePattern(PreservedAllocation.NumInstances * FInstanceSceneShaderData::GetDataStrideInFloat4s(), 1000000.0f);
	const TArray<FVector4f> PayloadPattern = MakePattern(PreservedAllocation.NumPayloadFloat4s, 2000000.0f);
	WriteGPUSceneData(Scene, PreservedAllocation, InstancePattern, PayloadPattern);

	auto TestPreserved = [this, Scene, &PreservedAllocation, &InstancePattern, &PayloadPattern](const TCHAR* What)
	{
		TArray<FVector4f> InstanceData;
		TArray<FVector4f> PayloadData;
		ReadGPUSceneData(Scene, PreservedAllocation, InstanceData, PayloadData);
		TestData(*this, FString::Printf(TEXT("%s: GPU-only instance data"), What), InstanceData, InstancePattern);
		TestData(*this, FString::Printf(TEXT("%s: GPU-only payload data"), What), PayloadData, PayloadPattern);
	};
	TestPreserved(TEXT("Written"));

	// Unrelated growth past the instance threshold latches reserved resources.
	FTestPrimitive* Large = TestScene.AddPrimitive(5000);
	FTestPrimitive* Tail = TestScene.AddPrimitive(64);
	TestScene.Process();
	TestBuffersReserved(TEXT("Scene growth"), true);
	TestPreserved(TEXT("Scene growth switched to reserved"));

	CVars.Set(TEXT("r.GPUScene.UseReservedResources"), 0);
	TestScene.Process();
	TestBuffersReserved(TEXT("r.GPUScene.UseReservedResources 0"), false);
	TestPreserved(TEXT("Switched from reserved"));

	CVars.Set(TEXT("r.GPUScene.UseReservedResources"), 1);
	TestScene.Process();
	TestBuffersReserved(TEXT("r.GPUScene.UseReservedResources 1"), true);
	TestPreserved(TEXT("Switched back to reserved"));

	// A full upload must neither clear existing GPU-only instances nor drop the clear queued for a removed primitive.
	const FAllocation LargeAllocation = TestScene.GetAllocation(Large);
	const FAllocation TailAllocation = TestScene.GetAllocation(Tail);
	// A removed range at the end of the allocator is clamped away instead of cleared.
	if (!TestTrue(TEXT("Removed range is below the instance high water mark"), TailAllocation.InstanceOffset >= LargeAllocation.InstanceOffset + LargeAllocation.NumInstances))
	{
		return false;
	}
	const TArray<FVector4f> LargePattern = MakePattern(LargeAllocation.NumInstances * FInstanceSceneShaderData::GetDataStrideInFloat4s(), 3000000.0f);
	WriteGPUSceneData(Scene, LargeAllocation, LargePattern, TArray<FVector4f>());

	CVars.Set(TEXT("r.GPUScene.UploadEveryFrame"), 1);
	TestScene.RemovePrimitive(Large);
	TestScene.Process();
	CVars.Set(TEXT("r.GPUScene.UploadEveryFrame"), 0);
	TestPreserved(TEXT("Full upload"));

	// Clearing rewrites only the packed primitive ID and flags in X of the first array.
	TArray<FVector4f> RemovedData;
	TArray<FVector4f> UnusedPayload;
	FAllocation RemovedAllocation = LargeAllocation;
	RemovedAllocation.NumPayloadFloat4s = 0;
	ReadGPUSceneData(Scene, RemovedAllocation, RemovedData, UnusedPayload);
	int32 NumUncleared = 0;
	for (uint32 Index = 0; Index < LargeAllocation.NumInstances; ++Index)
	{
		NumUncleared += RemovedData[Index].X == LargePattern[Index].X ? 1 : 0;
	}
	TestEqual(TEXT("Full upload: instances of the removed primitive are cleared"), NumUncleared, 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneDefragKeepsGPUOnlyInstancesTest,
	"System.Renderer.GPUScene.DefragKeepsGPUOnlyInstances",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FGPUSceneDefragKeepsGPUOnlyInstancesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Private::GPUSceneReservedResourceTests;

	if (!CanTestGPUScene(*this))
	{
		return true;
	}

	FCVarOverrides CVars(*this);
	CVars.Set(TEXT("r.GPUScene.Defrag.Enable"), 1);
	CVars.Set(TEXT("r.GPUScene.Defrag.FramePeriod"), 1);
	CVars.Set(TEXT("r.GPUScene.Defrag.MaxPrimitivesPerFrame"), 16);
	CVars.Set(TEXT("r.GPUScene.UploadEveryFrame"), 0);
	FlushRenderingCommands();

	FTestScene TestScene;
	FScene* Scene = TestScene.GetScene();
	if (!TestNotNull(TEXT("Initialized world has a real renderer scene"), Scene))
	{
		return false;
	}

	FTestPrimitive* Removed = TestScene.AddPrimitive(256);
	FTestPrimitive* Kept = TestScene.AddPrimitive(64);
	TestScene.Process();

	const FAllocation RemovedAllocation = TestScene.GetAllocation(Removed);
	const FAllocation KeptAllocation = TestScene.GetAllocation(Kept);
	if (!TestTrue(TEXT("GPU-only primitive has instance and payload slots"), KeptAllocation.NumInstances == 64 && KeptAllocation.NumPayloadFloat4s > 0))
	{
		return false;
	}
	// Defrag only moves primitives at or above the packed size, which the removal brings down to the kept primitive's instances.
	if (!TestTrue(TEXT("Kept primitive sits above the removed one"), KeptAllocation.InstanceOffset >= RemovedAllocation.InstanceOffset + RemovedAllocation.NumInstances))
	{
		return false;
	}
	const TArray<FVector4f> InstancePattern = MakePattern(KeptAllocation.NumInstances * FInstanceSceneShaderData::GetDataStrideInFloat4s(), 1000000.0f);
	const TArray<FVector4f> PayloadPattern = MakePattern(KeptAllocation.NumPayloadFloat4s, 2000000.0f);
	WriteGPUSceneData(Scene, KeptAllocation, InstancePattern, PayloadPattern);

	TestScene.RemovePrimitive(Removed);
	constexpr int32 NumDefragUpdates = 3;
	for (int32 Index = 0; Index < NumDefragUpdates; ++Index)
	{
		TestScene.Process();
	}

	const FAllocation DefraggedAllocation = TestScene.GetAllocation(Kept);
	TestEqual(TEXT("GPU-only instances stay where they are"), DefraggedAllocation.InstanceOffset, KeptAllocation.InstanceOffset);
	TestEqual(TEXT("GPU-only payload stays where it is"), DefraggedAllocation.PayloadOffset, KeptAllocation.PayloadOffset);

	TArray<FVector4f> InstanceData;
	TArray<FVector4f> PayloadData;
	ReadGPUSceneData(Scene, DefraggedAllocation, InstanceData, PayloadData);
	TestData(*this, TEXT("Defrag: GPU-only instance data"), InstanceData, InstancePattern);
	TestData(*this, TEXT("Defrag: GPU-only payload data"), PayloadData, PayloadPattern);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneDefragSkipsPrimitivesWithoutInstanceDataTest,
	"System.Renderer.GPUScene.DefragSkipsPrimitivesWithoutInstanceData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FGPUSceneDefragSkipsPrimitivesWithoutInstanceDataTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Private::GPUSceneReservedResourceTests;

	if (!CanTestGPUScene(*this))
	{
		return true;
	}

	FCVarOverrides CVars(*this);
	CVars.Set(TEXT("r.GPUScene.Defrag.Enable"), 1);
	CVars.Set(TEXT("r.GPUScene.Defrag.FramePeriod"), 1);
	CVars.Set(TEXT("r.GPUScene.Defrag.MaxPrimitivesPerFrame"), 16);
	CVars.Set(TEXT("r.GPUScene.UploadEveryFrame"), 0);
	FlushRenderingCommands();

	FTestScene TestScene;
	FScene* Scene = TestScene.GetScene();
	if (!TestNotNull(TEXT("Initialized world has a real renderer scene"), Scene))
	{
		return false;
	}

	FTestPrimitive* Removed = TestScene.AddPrimitive(256);
	FTestPrimitive* Single = TestScene.AddSingleInstancePrimitive();
	TestScene.Process();

	const FAllocation RemovedAllocation = TestScene.GetAllocation(Removed);
	const FAllocation SingleAllocation = TestScene.GetAllocation(Single);
	if (!TestTrue(TEXT("Primitive without instance data buffers has one instance"), SingleAllocation.NumInstances == 1))
	{
		return false;
	}
	if (!TestTrue(TEXT("Single instance primitive sits above the removed one"), SingleAllocation.InstanceOffset >= RemovedAllocation.InstanceOffset + RemovedAllocation.NumInstances))
	{
		return false;
	}

	TestScene.RemovePrimitive(Removed);
	constexpr int32 NumDefragUpdates = 3;
	for (int32 Index = 0; Index < NumDefragUpdates; ++Index)
	{
		TestScene.Process();
	}

	TestEqual(TEXT("A primitive without instance data buffers stays where it is"), TestScene.GetAllocation(Single).InstanceOffset, SingleAllocation.InstanceOffset);

	return true;
}

// The positive control for the defrag tests above: a primitive with CPU instance data moves down into the hole, also while it has
// a pending update that dirties no scene data.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGPUSceneDefragRelocatesCPUInstancesTest,
	"System.Renderer.GPUScene.DefragRelocatesCPUInstances",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FGPUSceneDefragRelocatesCPUInstancesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Private::GPUSceneReservedResourceTests;

	if (!CanTestGPUScene(*this))
	{
		return true;
	}

	FCVarOverrides CVars(*this);
	CVars.Set(TEXT("r.GPUScene.Defrag.Enable"), 1);
	CVars.Set(TEXT("r.GPUScene.Defrag.FramePeriod"), 1);
	CVars.Set(TEXT("r.GPUScene.Defrag.MaxPrimitivesPerFrame"), 16);
	CVars.Set(TEXT("r.GPUScene.UploadEveryFrame"), 0);
	FlushRenderingCommands();

	for (const bool bWithNoDirtyUpdate : { false, true })
	{
		const TCHAR* What = bWithNoDirtyUpdate ? TEXT("With a pending update that dirties no scene data") : TEXT("Without pending updates");

		FTestScene TestScene;
		FScene* Scene = TestScene.GetScene();
		if (!TestNotNull(TEXT("Initialized world has a real renderer scene"), Scene))
		{
			return false;
		}

		FTestPrimitive* Removed = TestScene.AddPrimitive(256);
		FTestPrimitive* Moved = TestScene.AddCPUInstancesPrimitive(64);
		TestScene.Process();

		const FAllocation RemovedAllocation = TestScene.GetAllocation(Removed);
		const FAllocation MovedAllocation = TestScene.GetAllocation(Moved);
		if (!TestTrue(FString::Printf(TEXT("%s: CPU instance primitive sits above the removed one"), What), MovedAllocation.InstanceOffset >= RemovedAllocation.InstanceOffset + RemovedAllocation.NumInstances))
		{
			return false;
		}

		TestScene.RemovePrimitive(Removed);
		constexpr int32 NumDefragUpdates = 3;
		for (int32 Index = 0; Index < NumDefragUpdates; ++Index)
		{
			// An update that changes neither the primitive's instances nor its transform
			if (bWithNoDirtyUpdate)
			{
				Moved->SceneData.GetStateStreamHandle().SetComponentData(UE::StateStream::Primitive::FOcclusionBoundsComponent{ .OcclusionBoundsSlack = 1.0f });
			}
			TestScene.Process();
		}

		const FAllocation DefraggedAllocation = TestScene.GetAllocation(Moved);
		TestTrue(FString::Printf(TEXT("%s: CPU instances move down into the hole"), What), DefraggedAllocation.InstanceOffset < MovedAllocation.InstanceOffset);
		TestEqual(FString::Printf(TEXT("%s: the moved primitive keeps its instances"), What), DefraggedAllocation.NumInstances, MovedAllocation.NumInstances);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
