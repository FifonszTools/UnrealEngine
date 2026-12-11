// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

#include "Decals/DecalDesc.h"
#include "Decals/DecalSceneExtension.h"
#include "Engine/World.h"
#include "GlobalShader.h"
#include "GPUSceneWriter.h"
#include "InstanceDataSceneProxy.h"
#include "Materials/Material.h"
#include "MaterialDomain.h"
#include "PathTracing.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "PrimitiveSceneDesc.h"
#include "PrimitiveSceneInfo.h"
#include "PrimitiveSceneInfoData.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "SceneData.h"
#include "ScenePrivate.h"
#include "SceneProxies/DecalSceneProxy.h"
#include "ShaderParameterStruct.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"

/**
 * Test-only owner of instanced decal primitives, the reference for owners with many decals in one primitive (Niagara,
 * FastGeo, Mass). It registers ONE decal primitive with N instances through FPrimitiveSceneDesc, either CPU-built
 * (FDecalPrimitiveSceneProxyDesc::Instances) or GPU-only and written from compute
 * (FDecalPrimitiveSceneProxyDesc::NumGPUInstances, FSceneInterface::UpdatePrimitiveInstancesFromCompute and
 * DecalInstanceWriter.ush). Not shipped: compiled with the automation tests only.
 */
namespace UE::DecalInstancingTests
{
	/** Writes GPU-only decal instances from a CPU copy (DecalInstanceWriterTest.usf). */
	class FWriteDecalInstancesCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FWriteDecalInstancesCS);
		SHADER_USE_PARAMETER_STRUCT(FWriteDecalInstancesCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
#if ENABLE_SCENE_DATA_DX11_UB_ERROR_WORKAROUND
			SHADER_PARAMETER_STRUCT_INCLUDE(FGPUSceneWriterParameters, GPUSceneWriterParameters)
#else
			SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FGPUSceneWriterUniformParameters, GPUSceneWriterUB)
#endif
			SHADER_PARAMETER(uint32, PrimitiveId)
			SHADER_PARAMETER(uint32, InstanceSceneDataOffset)
			SHADER_PARAMETER(uint32, PackedInstanceSceneDataFlags)
			SHADER_PARAMETER(uint32, NumInstances)
			SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, DecalInstances)
		END_SHADER_PARAMETER_STRUCT()

		static constexpr uint32 ThreadGroupSize = 64;

		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
		{
			return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
		}

		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("VF_SUPPORTS_PRIMITIVE_SCENE_DATA"), 1);
			OutEnvironment.SetDefine(TEXT("THREAD_GROUP_SIZE"), ThreadGroupSize);
		}
	};
	IMPLEMENT_GLOBAL_SHADER(FWriteDecalInstancesCS, "/Engine/Private/DecalInstanceWriterTest.usf", "WriteDecalInstancesCS", SF_Compute);

	/** The scene tests need a render scene, a null RHI world has none. */
	static bool CanRunSceneTests()
	{
		return !GUsingNullRHI && FApp::CanEverRender();
	}

	/** FWriteDecalInstancesCS is only compiled for SM5 platforms. */
	static bool CanWriteGPUInstances()
	{
		return !GUsingNullRHI && GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5;
	}

	/**
	 * Float4s per instance in the upload buffer: decal to primitive (3 columns), colour, (spawn time, fade screen size),
	 * (fade out start delay, fade out duration, fade in start delay, fade in duration).
	 */
	constexpr int32 NumFloat4sPerInstance = 6;

	static TArray<FVector4f> PackInstances(TConstArrayView<FDecalInstance> InInstances)
	{
		TArray<FVector4f> Packed;
		Packed.Reserve(InInstances.Num() * NumFloat4sPerInstance);
		for (const FDecalInstance& Instance : InInstances)
		{
			const FMatrix44f& M = Instance.LocalToPrimitive;
			for (int32 Column = 0; Column < 3; ++Column)
			{
				Packed.Emplace(M.M[0][Column], M.M[1][Column], M.M[2][Column], M.M[3][Column]);
			}
			const FDecalLifetimeFade& Fade = Instance.LifetimeFade;
			Packed.Emplace(Instance.Color.R, Instance.Color.G, Instance.Color.B, Instance.Color.A);
			Packed.Emplace(Fade.SpawnTime, Instance.FadeScreenSize, 0.0f, 0.0f);
			Packed.Emplace(Fade.FadeOutStartDelay, Fade.FadeOutDuration, Fade.FadeInStartDelay, Fade.FadeInDuration);
		}
		return Packed;
	}

	/** One instanced decal primitive. Game thread object, deleted on the render thread after its removal. */
	class FInstancedDecalTestOwner
	{
	public:
		/** Adds the primitive to the scene. InInstances are relative to InPrimitiveToWorld, in draw order. */
		void Add(FSceneInterface& InScene, UMaterialInterface* InMaterial, const int32 InSortOrder, const FTransform& InPrimitiveToWorld, TArray<FDecalInstance>&& InInstances, const bool bInGPUWritten)
		{
			check(IsInGameThread() && !SceneData.SceneProxy);
			Scene = &InScene;
			Instances = MoveTemp(InInstances);
			bGPUWritten = bInGPUWritten;

			FDecalDesc DecalDesc;
			DecalDesc.DecalMaterial = InMaterial;
			DecalDesc.SortOrder = InSortOrder;
			DecalDesc.bDrawInGame = true;
			DecalDesc.bDrawInEditor = true;
			DecalDesc.bShouldFade = false;

			FDecalPrimitiveSceneProxyDesc ProxyDesc;
			FDecalSceneProxy::InitProxyDesc(DecalDesc, ProxyDesc);
			if (bGPUWritten)
			{
				ProxyDesc.NumGPUInstances = Instances.Num();
			}
			else
			{
				ProxyDesc.Instances = Instances;
			}
			ProxyDesc.Scene = &InScene;
			ProxyDesc.World = InScene.GetWorld();
			ProxyDesc.FeatureLevel = InScene.GetFeatureLevel();
			ProxyDesc.ComponentId = SceneData.PrimitiveSceneId;

			FDecalSceneProxy* SceneProxy = new FDecalSceneProxy(ProxyDesc, DecalDesc);
			SceneData.SceneProxy = SceneProxy;

			const FBoxSphereBounds LocalBounds = FDecalSceneProxy::GetInstancesLocalBounds(Instances);
			SceneDesc.ProxyDesc = nullptr;
			SceneDesc.PrimitiveComponentInterface = nullptr;
			SceneDesc.PrimitiveSceneData = &SceneData;
			SceneDesc.SceneProxy = SceneProxy;
			SceneDesc.Mobility = EComponentMobility::Movable;
			SceneDesc.LocalBounds = LocalBounds;
			SceneDesc.Bounds = LocalBounds.TransformBy(InPrimitiveToWorld);
			SceneDesc.RenderMatrix = InPrimitiveToWorld.ToMatrixWithScale();
			SceneDesc.AttachmentRootPosition = InPrimitiveToWorld.GetLocation();
			SceneDesc.World = InScene.GetWorld();
			SceneDesc.SourceTypeId = UE::StateStream::GetSourceTypeId<FInstancedDecalTestOwner>();

			UE::StateStream::Primitive::CreateSceneProxy(InScene.GetWorld(), &SceneDesc);

			if (bGPUWritten)
			{
				// The first write goes with the add, GPU-only instance slots hold nothing before it.
				WriteGPUInstances();
			}
		}

		/** Writes the GPU-only instances from compute. Owners call this whenever their instances change. */
		void WriteGPUInstances()
		{
			if (!bGPUWritten || !SceneData.SceneProxy || !Scene)
			{
				return;
			}

			TArray<FVector4f> Packed = PackInstances(Instances);
			const uint32 NumInstances = uint32(Instances.Num());
			UE::StateStream::Primitive::UpdateComputeInstances(SceneData, FGPUSceneWriteDelegate::CreateLambda(
				[Packed = MoveTemp(Packed), NumInstances](FRDGBuilder& GraphBuilder, const FGPUSceneWriteDelegateParams& Params)
				{
					FRDGBufferRef InstanceBuffer = CreateStructuredBuffer(GraphBuilder, TEXT("DecalInstancingTest.Instances"), Packed);

					FWriteDecalInstancesCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FWriteDecalInstancesCS::FParameters>();
#if ENABLE_SCENE_DATA_DX11_UB_ERROR_WORKAROUND
					PRAGMA_DISABLE_DEPRECATION_WARNINGS
					PassParameters->GPUSceneWriterParameters = Params.GPUWriteParams;
					PRAGMA_ENABLE_DEPRECATION_WARNINGS
#else
					PassParameters->GPUSceneWriterUB = Params.GPUSceneWriterUB;
#endif
					PassParameters->PrimitiveId = Params.PersistentPrimitiveId;
					PassParameters->InstanceSceneDataOffset = Params.InstanceSceneDataOffset;
					PassParameters->PackedInstanceSceneDataFlags = Params.PackedInstanceSceneDataFlags;
					PassParameters->NumInstances = NumInstances;
					PassParameters->DecalInstances = GraphBuilder.CreateSRV(InstanceBuffer);

					TShaderMapRef<FWriteDecalInstancesCS> ComputeShader(GetGlobalShaderMap(GMaxRHIShaderPlatform));
					FComputeShaderUtils::AddPass(
						GraphBuilder,
						RDG_EVENT_NAME("DecalInstancingTest.WriteInstances"),
						ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
						ComputeShader,
						PassParameters,
						FComputeShaderUtils::GetGroupCount(NumInstances, FWriteDecalInstancesCS::ThreadGroupSize));
				}));
		}

		/** Removes the primitive and deletes the owner on the render thread. */
		static void RemoveAndDelete(FInstancedDecalTestOwner* InOwner)
		{
			check(IsInGameThread());
			if (InOwner->SceneData.SceneProxy && InOwner->Scene)
			{
				UE::StateStream::Primitive::ReleaseSceneProxy(&InOwner->SceneDesc);
				InOwner->Scene->ReleasePrimitive(&InOwner->SceneDesc);
			}
			ENQUEUE_RENDER_COMMAND(FDeleteInstancedDecalTestOwner)(
				[InOwner](FRHICommandListBase&)
				{
					delete InOwner;
				});
		}

		const FDecalSceneProxy* GetProxy() const { return static_cast<const FDecalSceneProxy*>(SceneData.SceneProxy); }

	private:
		FSceneInterface* Scene = nullptr;
		FPrimitiveSceneInfoData SceneData;
		FPrimitiveSceneDesc SceneDesc;
		TArray<FDecalInstance> Instances;
		bool bGPUWritten = false;
	};

	/** Deterministic test layout: a grid of overlapping decals, mixed colours, fades and rotations by 90 degrees. */
	static TArray<FDecalInstance> MakeTestInstances(const int32 InNumInstances)
	{
		TArray<FDecalInstance> Result;
		for (int32 Index = 0; Index < InNumInstances; ++Index)
		{
			const FTransform DecalToPrimitive(FRotator(-90.0f, 90.0f * float(Index % 4), 0.0f), FVector(100.0f * float(Index % 40), 100.0f * float(Index / 40), 0.0f));
			FDecalInstance& Instance = Result.AddDefaulted_GetRef();
			Instance.LocalToPrimitive = FDecalInstance::MakeLocalToPrimitive(DecalToPrimitive, FVector(64.0f, 64.0f + 32.0f * float(Index % 2), 96.0f));
			Instance.Color = FLinearColor(float(Index % 7) / 6.0f, float(Index % 5) / 4.0f, float(Index % 3) / 2.0f, 1.0f);
			Instance.LifetimeFade = FDecalLifetimeFade::Make(0.0f, (Index % 3 == 0) ? 2.0f + float(Index % 5) : 0.0f, 1.0f, 0.0f, 0.0f);
			Instance.FadeScreenSize = (Index % 4 == 0) ? 0.01f : 0.0f;
		}
		return Result;
	}

	/** InInstance as stored in the decal payload extension and read back (fade timings at half precision). */
	static FDecalInstance RoundTripPayload(FDecalInstance const& InInstance)
	{
		FVector4f Payload[UE::Decal::Payload::NumFloat4s];
		InInstance.WritePayload(Payload);
		FDecalInstance Result = InInstance;
		Result.ReadPayload(Payload);
		return Result;
	}

	/** Runs the scene update that feeds the decal extension, then InFunc on the render thread. */
	static void UpdateSceneAndRead(UWorld* InWorld, FScene* InScene, TFunction<void()>&& InFunc)
	{
		InWorld->SendAllEndOfFrameUpdates();
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(FDecalInstancingTestUpdate, InScene)(
			[InScene, &InFunc](FRHICommandListImmediate& RHICmdList)
			{
				// The reads are unsynchronized root accesses, so the update's tasks must be waited (scope closed) first.
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
					InScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
					GraphBuilder.Execute();
				}
				InFunc();
			});
		FlushRenderingCommands();
	}
}

/** One decal primitive with N GPU-only instances written from compute: one tracked primitive, N GPUScene instances. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalGPUInstancedPrimitiveTest, "System.Renderer.Decals.Instancing.GPUWrittenPrimitive", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FDecalGPUInstancedPrimitiveTest::RunTest(const FString& Parameters)
{
	using namespace UE::DecalInstancingTests;

	if (!CanRunSceneTests() || !CanWriteGPUInstances())
	{
		AddInfo(TEXT("Skipped: needs an SM5 RHI that executes GPU work."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("DecalGPUInstancingTestWorld"));
	if (!TestNotNull(TEXT("World"), World) || !World->Scene || !World->Scene->GetRenderScene())
	{
		return false;
	}
	FScene* Scene = World->Scene->GetRenderScene();

	int32 NumDecalsBefore = 0;
	UpdateSceneAndRead(World, Scene, [Scene, &NumDecalsBefore]()
	{
		NumDecalsBefore = Scene->GetExtension<FDecalSceneExtension>().GetNumDecals();
	});

	constexpr int32 NumInstances = 1000;
	FInstancedDecalTestOwner* Owner = new FInstancedDecalTestOwner();
	Owner->Add(*World->Scene, UMaterial::GetDefaultMaterial(MD_DeferredDecal), 0, FTransform::Identity, MakeTestInstances(NumInstances), true);

	int32 NumDecals = 0;
	int32 NumSceneInstances = 0;
	bool bGPUOnly = false;
	bool bTracked = false;
	int32 NumPayloadExtensionFloat4s = 0;
	uint32 AllocatedPayloadExtensionSize = 0;
	uint32 InvalidationCounterBeforeWrite = 0;
	uint32 InvalidationCounterAfterWrite = 0;
	UpdateSceneAndRead(World, Scene, [&]()
	{
		const FDecalSceneExtension& Extension = Scene->GetExtension<FDecalSceneExtension>();
		NumDecals = Extension.GetNumDecals();
		const FDecalSceneProxy* Proxy = Owner->GetProxy();
		const FPrimitiveSceneInfo* SceneInfo = Proxy ? Proxy->GetPrimitiveSceneInfo() : nullptr;
		if (!SceneInfo)
		{
			return;
		}
		bTracked = Extension.IsDecalPrimitive(SceneInfo->GetSceneDataId());
		NumSceneInstances = SceneInfo->GetNumInstanceSceneDataEntries();
		bGPUOnly = Proxy->HasGPUOnlyInstances() && Proxy->IsInstanceDataGPUOnly();
		NumPayloadExtensionFloat4s = Proxy->GetInstanceSceneDataBuffers()->GetNumPayloadExtensionFloat4s();
		AllocatedPayloadExtensionSize = Scene->PrimitiveData.InstanceDataAllocations[SceneInfo->GetSceneDataId()].InstancePayloadExtensionSize;
		InvalidationCounterBeforeWrite = Scene->GetExtension<FPathTracingSceneExtension>().GetInvalidationCounter();
	});

	// Some owners rewrite their instances from compute every frame, that must not restart path traced accumulation.
	Owner->WriteGPUInstances();
	UpdateSceneAndRead(World, Scene, [&]()
	{
		InvalidationCounterAfterWrite = Scene->GetExtension<FPathTracingSceneExtension>().GetInvalidationCounter();
	});

	TestEqual(TEXT("One decal primitive added"), NumDecals, NumDecalsBefore + 1);
	TestTrue(TEXT("The extension tracks the GPU-written primitive"), bTracked);
	TestTrue(TEXT("Instance data is GPU-only"), bGPUOnly);
	TestEqual(TEXT("GPUScene allocates one instance per decal"), NumSceneInstances, NumInstances);
	TestEqual(TEXT("GPU-only instances declare the decal payload extension size"), NumPayloadExtensionFloat4s, UE::Decal::Payload::NumFloat4s);
	TestEqual(TEXT("The primitive data carries the payload extension size"), AllocatedPayloadExtensionSize, uint32(UE::Decal::Payload::NumFloat4s));
	TestEqual(TEXT("A compute write does not invalidate path traced output"), InvalidationCounterAfterWrite, InvalidationCounterBeforeWrite);

	FInstancedDecalTestOwner::RemoveAndDelete(Owner);
	UpdateSceneAndRead(World, Scene, [Scene, &NumDecals]()
	{
		NumDecals = Scene->GetExtension<FDecalSceneExtension>().GetNumDecals();
	});
	TestEqual(TEXT("Removing the primitive drops it from the extension"), NumDecals, NumDecalsBefore);

	World->DestroyWorld(false);
	return true;
}

/** Decal payload fade: pack and unpack, opacity against the exact fade, MakeFromNormalized and Rebase. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalPayloadFadeRoundTripTest, "System.Renderer.Decals.Instancing.PayloadFadeRoundTrip", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext)
bool FDecalPayloadFadeRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::DecalInstancingTests;

	struct FCase
	{
		float SpawnTime;
		float FadeDuration;
		float FadeStartDelay;
		float FadeInDuration;
		float FadeInStartDelay;
	};
	const FCase Cases[] =
	{
		{ 12.5f, 2.0f, 1.0f, 0.0f, 0.0f },
		{ 1234.567f, 0.25f, 0.0f, 0.5f, 0.1f },
		{ 3.0f, 0.0f, 0.0f, 1.5f, 2.0f },
		{ 86400.0f, 30.0f, 600.0f, 0.0f, 0.0f },
		{ 50.0f, 0.033f, 0.0f, 0.0f, 0.0f },
	};

	for (const FCase& Case : Cases)
	{
		FDecalInstance Instance;
		Instance.Color = FLinearColor(0.1f, 0.2f, 0.3f, 0.4f);
		Instance.FadeScreenSize = 0.01f;
		Instance.LifetimeFade = FDecalLifetimeFade::Make(Case.SpawnTime, Case.FadeDuration, Case.FadeStartDelay, Case.FadeInDuration, Case.FadeInStartDelay);
		const FDecalInstance Stored = RoundTripPayload(Instance);

		TestTrue(TEXT("Colour is stored exactly"), Stored.Color == Instance.Color);
		TestEqual(TEXT("Fade screen size is stored exactly"), Stored.FadeScreenSize, Instance.FadeScreenSize);
		TestEqual(TEXT("Spawn time is stored exactly"), Stored.LifetimeFade.SpawnTime, Case.SpawnTime);
		TestEqual(TEXT("A disabled fade out stays disabled"), Stored.LifetimeFade.FadeOutDuration > 0.0f, Case.FadeDuration > 0.0f);
		TestEqual(TEXT("A disabled fade in stays disabled"), Stored.LifetimeFade.FadeInDuration > 0.0f, Case.FadeInDuration > 0.0f);

		// Halves have 11 significant bits.
		TestNearlyEqual(TEXT("Fade out duration"), Stored.LifetimeFade.FadeOutDuration, Instance.LifetimeFade.FadeOutDuration, FMath::Abs(Instance.LifetimeFade.FadeOutDuration) / 1024.0f);
		TestNearlyEqual(TEXT("Fade out start delay"), Stored.LifetimeFade.FadeOutStartDelay, Instance.LifetimeFade.FadeOutStartDelay, FMath::Abs(Instance.LifetimeFade.FadeOutStartDelay) / 1024.0f);
		TestNearlyEqual(TEXT("Fade in duration"), Stored.LifetimeFade.FadeInDuration, Instance.LifetimeFade.FadeInDuration, FMath::Abs(Instance.LifetimeFade.FadeInDuration) / 1024.0f);
		TestNearlyEqual(TEXT("Fade in start delay"), Stored.LifetimeFade.FadeInStartDelay, Instance.LifetimeFade.FadeInStartDelay, FMath::Abs(Instance.LifetimeFade.FadeInStartDelay) / 1024.0f);

		const float End = Case.SpawnTime + FMath::Max(Case.FadeStartDelay + Case.FadeDuration, Case.FadeInStartDelay + Case.FadeInDuration) + 1.0f;
		int32 NumOpacityErrors = 0;
		for (int32 Step = 0; Step <= 64; ++Step)
		{
			const float Time = FMath::Lerp(Case.SpawnTime, End, float(Step) / 64.0f);
			const float Exact = Instance.LifetimeFade.Evaluate(Time);
			const float FromStored = Stored.LifetimeFade.Evaluate(Time);
			const float Tolerance = 1.0f / 512.0f + (Case.FadeDuration > 0.0f ? Case.FadeStartDelay / (1024.0f * Case.FadeDuration) : 0.0f) + (Case.FadeInDuration > 0.0f ? Case.FadeInStartDelay / (1024.0f * Case.FadeInDuration) : 0.0f);
			if (FMath::Abs(Exact - FromStored) > Tolerance)
			{
				++NumOpacityErrors;
				AddInfo(FString::Printf(TEXT("Spawn %f time %f: exact %f stored %f"), Case.SpawnTime, Time, Exact, FromStored));
			}
		}
		TestEqual(TEXT("Lifetime opacity of the stored fade matches the exact one"), NumOpacityErrors, 0);
	}

	// Also opaque in the first second of world time.
	const FDecalLifetimeFade NoFade;
	TestEqual(TEXT("No fade is opaque at 0.5 s"), NoFade.Evaluate(0.5f), 1.0f);
	TestEqual(TEXT("No fade is opaque at 1000 s"), NoFade.Evaluate(1000.0f), 1.0f);

	// Fade out from 10 s, 1 s delay, 2 s duration: opaque until 11 s, half at 12 s, gone at 13 s.
	const FDecalLifetimeFade FadeOut = FDecalLifetimeFade::Make(10.0f, 2.0f, 1.0f, 0.0f, 0.0f);
	TestEqual(TEXT("Fade out: opaque before the delay"), FadeOut.Evaluate(10.5f), 1.0f);
	TestNearlyEqual(TEXT("Fade out: half way"), FadeOut.Evaluate(12.0f), 0.5f, 1.e-5f);
	TestEqual(TEXT("Fade out: gone after the duration"), FadeOut.Evaluate(13.5f), 0.0f);

	{
		const float InvFadeDuration = 1.0f / 2.0f;
		const float FadeStartDelayNormalized = (10.0f + 1.0f + 2.0f) * InvFadeDuration;
		const FDecalLifetimeFade FromNormalized = FDecalLifetimeFade::MakeFromNormalized(InvFadeDuration, FadeStartDelayNormalized, 1.0f, 0.0f);
		TestEqual(TEXT("Normalized: the fade in default is no fade in"), FromNormalized.FadeInDuration, 0.0f);
		for (const float Time : { 10.5f, 11.0f, 12.0f, 12.75f, 14.0f })
		{
			TestNearlyEqual(TEXT("Normalized: same opacity as the fade it came from"), FromNormalized.Evaluate(Time), FadeOut.Evaluate(Time), 1.e-4f);
		}

		const float InvFadeInDuration = 1.0f / 0.5f;
		const float FadeInStartDelayNormalized = (10.0f + 0.25f) * -InvFadeInDuration;
		const FDecalLifetimeFade Both = FDecalLifetimeFade::Make(10.0f, 2.0f, 1.0f, 0.5f, 0.25f);
		const FDecalLifetimeFade BothFromNormalized = FDecalLifetimeFade::MakeFromNormalized(InvFadeDuration, FadeStartDelayNormalized, InvFadeInDuration, FadeInStartDelayNormalized);
		for (const float Time : { 10.1f, 10.3f, 10.5f, 11.0f, 12.0f, 13.5f })
		{
			TestNearlyEqual(TEXT("Normalized: same opacity with a fade in"), BothFromNormalized.Evaluate(Time), Both.Evaluate(Time), 1.e-4f);
		}
	}

	{
		FDecalLifetimeFade Rebased = FDecalLifetimeFade::Make(10.0f, 2.0f, 1.0f, 0.5f, 0.25f);
		const FDecalLifetimeFade Original = Rebased;
		Rebased.Rebase(11.5f);
		for (const float Time : { 10.1f, 10.4f, 11.0f, 12.0f, 13.5f })
		{
			TestNearlyEqual(TEXT("Rebase keeps the opacity"), Rebased.Evaluate(Time), Original.Evaluate(Time), 1.e-5f);
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
