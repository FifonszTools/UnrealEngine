// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterQueryProxy.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "WaterQuerySubsystem.h"
#include "WaterViewDataDefinitions.h"
#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "DynamicData/WaterDataAtlasStorage.h"
#include "DynamicData/WaterRenderData.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Math/Float16Color.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#include "Editor.h"
#include "WaterBodyLakeActor.h"
#include "Components/BoxComponent.h"
#include "Engine/World.h"
#include "Misc/ScopeExit.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "UObject/StrongObjectPtrTemplates.h"
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterQueryBatchTest, "Water.Query.MixedReadback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterQueryBatchTest::RunTest(const FString& Parameters)
{
	if (!WaterAtlasLayout::IsAtlasFormatSupported(PF_FloatRGBA))
	{
		AddInfo(TEXT("Water queries require an atlas-capable GPU."));
		return true;
	}

	/** Retain both slices past proxy shutdown so the test can verify result ownership as well as the sampled heights. */
	struct FResults
	{
		FWaterQueryResponse Levels;
		FWaterQueryResponse Surface;
		int32 Failures = 0;
		bool bPageRequestValid = false;
	};

	TSharedRef<FResults> Results = MakeShared<FResults>();
	ENQUEUE_RENDER_COMMAND(TestWaterQueryBatch)([Results](FRHICommandListImmediate& RHICmdList)
	{
		// Left texel is wet. The right texel contains a dilated height below ground.
		FTextureRHIRef Info = RHICmdList.CreateTexture(FRHITextureCreateDesc::Create2DArray(TEXT("WaterTest.QueryInfo"), FIntPoint(2, 1), 1, PF_FloatRGBA)
			.SetFlags(ETextureCreateFlags::ShaderResource).SetInitialState(ERHIAccess::SRVMask));
		if (Info == nullptr)
		{
			return;
		}

		uint32 Stride = 0;
		FFloat16Color* Pixels = static_cast<FFloat16Color*>(RHICmdList.LockTexture2DArray(Info, 0, 0, RLM_WriteOnly, Stride, false));
		if (Pixels == nullptr)
		{
			return;
		}

		Pixels[0] = FFloat16Color(FLinearColor(0, 0, 0.25f, 0));
		Pixels[1] = FFloat16Color(FLinearColor(0, 0, 0.5f, 1));
		RHICmdList.UnlockTexture2DArray(Info, 0, 0, false);

		constexpr double Origin = 1000000000.0;
		FWaterStaticInfoData StaticInfo;
		StaticInfo.Zones.SetNum(4);
		FWaterZoneStaticInfo& Lake = StaticInfo.Zones[0];
		Lake.SurfaceBounds = FBox(FVector(Origin, 0, 20), FVector(Origin + 100, 100, 60));
		Lake.NumSlices = 1;
		Lake.SliceAABBs[0] = FVector4d(Origin, 0, Origin + 100, 100);
		Lake.TextureArray = Info;
		Lake.HeightExtents = FVector2f(0, 100);
		FWaterZoneStaticInfo& UpperLake = StaticInfo.Zones[2];
		UpperLake = Lake;
		UpperLake.OverlapPriority = 1;
		UpperLake.HeightExtents = FVector2f(100, 200);
		StaticInfo.Zones[3].SurfaceBounds = FBox(FVector(Origin + 200, 0, 0), FVector(Origin + 300, 100, 0));

		FWaterQueryProxy Proxy;
		const FVector Shore(Origin + 50, 50, 0);
		const FVector Dry(Origin + 75, 50, 0);
		const FVector Unready(Origin + 220, 50, 0);
		Proxy.Enqueue({ { Shore, Dry }, EWaterQueryMode::WaterLevel, 0, [Results](FWaterQueryResponse Response)
		{
			Results->Levels = MoveTemp(Response);
		} });

		Proxy.Enqueue({ { Shore, Unready }, EWaterQueryMode::SurfaceHeight, INDEX_NONE, [Results](FWaterQueryResponse Response)
		{
			Results->Failures += Response.Status == EWaterQueryStatus::NotServiced && Response.GetResults().IsEmpty();
		} });

		Proxy.Enqueue({ { Shore }, EWaterQueryMode::SurfaceHeight, INDEX_NONE, [Results](FWaterQueryResponse Response)
		{
			Results->Surface = MoveTemp(Response);
		} });

		FWaterQueryBatch Batch(StaticInfo);
		Proxy.BeginBatch(Batch);

		// Populate a real page under a nonzero compact writer index, independent of its persistent key.
		FRDGBuilder GraphBuilder(RHICmdList);
		FWaterDataAtlasData Atlas;
		Atlas.PreViewTranslation = FVector(-Origin, 0, 0);
		Atlas.OwnerViewKey = 12345;
		Atlas.ViewIndices->Add(1);
		Atlas.ViewIndices->Add(Atlas.OwnerViewKey);
		Atlas.Ladder = { 100.0f, WATER_SHAPE_PAGES_PER_RING_SIDE, 1 };
		Atlas.LadderGridAnchors.NumLODs = 1;
		Atlas.PageResTotal = 8;
		Atlas.AtlasPageCapacity = 1;
		Atlas.AtlasNumRows = 1;

		auto CreateBuffer = [&GraphBuilder](uint32 Count)
		{
			return GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Count), TEXT("WaterTest.QueryBuffer"));
		};

		Atlas.ArgsBuffer = CreateBuffer(1);
		Atlas.HashTableBuffer = CreateBuffer(Atlas.GetHashTableSize());
		Atlas.HashTableUAV = GraphBuilder.CreateUAV(Atlas.HashTableBuffer, PF_R32_UINT);
		Atlas.HashTablePayloadBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FUintVector4), Atlas.GetHashTableSize()),
			TEXT("WaterTest.QueryPayload"));
		Atlas.HashTablePayloadUAV = GraphBuilder.CreateUAV(Atlas.HashTablePayloadBuffer);
		Atlas.SlotToAtlasPageBuffer = CreateBuffer(Atlas.GetHashTableSize());
		Atlas.SlotToAtlasPageUAV = GraphBuilder.CreateUAV(Atlas.SlotToAtlasPageBuffer, PF_R32_UINT);
		Atlas.SlotToAtlasPageSRV = GraphBuilder.CreateSRV(Atlas.SlotToAtlasPageBuffer, PF_R32_UINT);
		Atlas.AtlasPageToSlotUAV = GraphBuilder.CreateUAV(CreateBuffer(1), PF_R32_UINT);
		Atlas.ZonePageCountUAV = GraphBuilder.CreateUAV(CreateBuffer(WATER_MAX_ZONES), PF_R32_UINT);
		Atlas.ZonePageListUAV = GraphBuilder.CreateUAV(CreateBuffer(WATER_MAX_ZONES), PF_R32_UINT);
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Atlas.ArgsBuffer, PF_R32_UINT), 0u);
		AddClearUAVPass(GraphBuilder, Atlas.ZonePageCountUAV, 0u);
		AddClearUAVPass(GraphBuilder, Atlas.HashTableUAV, 0u);
		AddClearUAVPass(GraphBuilder, Atlas.SlotToAtlasPageUAV, MAX_uint32);

		TOptional<IWaterDataAtlasPageRequestor::FPageRequestData> Pages = Batch.GetPageRequestData_RT(GraphBuilder, Atlas);
		if (Pages)
		{
			Results->bPageRequestValid = Pages->NumPositions == 1 && Pages->bCullPositionsValid && Pages->CullPositionsXY.Num() == 1 &&
				Pages->CullPositionsXY[0] == FVector2D(Shore) && Pages->CullPositionZones.Num() == 1 && Pages->CullPositionZones[0] == 2;
			FWaterDataAtlasStorage Storage({ .Label = TEXT("Displacement") });
			Storage.PopulatePagesForPositions_RenderThread(GraphBuilder, Atlas, GraphBuilder.CreateSRV(Pages->Buffer, PF_A32B32G32R32F), Pages->NumPositions);
		}

		Atlas.AtlasRDGTexture = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(8 * WATER_ATLAS_WIDTH_PAGES, 8), PF_FloatRGBA,
			FClearValueBinding::Black, TexCreate_UAV | TexCreate_ShaderResource), TEXT("WaterTest.QueryDisplacement"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Atlas.AtlasRDGTexture), FVector4f(0, 0, 7, 0));
		Proxy.EndBatch(GraphBuilder, Batch, Atlas);
		GraphBuilder.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		Proxy.EndFrame();
		Proxy.Shutdown();
	});
	FlushRenderingCommands();

	TestEqual(TEXT("A partially unavailable request fails as a unit"), Results->Failures, 1);
	TestTrue(TEXT("Only the valid surface point requests a page and keeps inputs alive in its own zone"), Results->bPageRequestValid);
	const TConstArrayView<float> Levels = Results->Levels.GetResults();
	const TConstArrayView<float> Surface = Results->Surface.GetResults();
	if (!TestEqual(TEXT("Level count"), Levels.Num(), 2) || !TestEqual(TEXT("Surface count"), Surface.Num(), 1))
	{
		return false;
	}

	TestEqual(TEXT("A dry neighbour does not bias the explicitly selected lake"), Levels[0], 25.0f);
	TestEqual(TEXT("All dry samples fall back to the surface range midpoint"), Levels[1], 40.0f);
	TestEqual(TEXT("The highest priority surface includes displacement"), Surface[0], 132.0f);
	TestTrue(TEXT("Both requests retain slices of one readback after shutdown"), Levels.GetData() == Surface.GetData() + 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterQueryTeardownTest, "Water.Query.Teardown", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterQueryTeardownTest::RunTest(const FString& Parameters)
{
	TSharedRef<int32> Failures = MakeShared<int32>(0);
	ENQUEUE_RENDER_COMMAND(TestWaterQueryTeardown)([Failures](FRHICommandListImmediate&)
	{
		FWaterQueryProxy Proxy;
		auto Fail = [Failures](FWaterQueryResponse Response)
		{
			*Failures += Response.Status == EWaterQueryStatus::NotServiced && Response.GetResults().IsEmpty();
		};

		Proxy.Enqueue({ { FVector::ZeroVector }, EWaterQueryMode::SurfaceHeight, INDEX_NONE, Fail });
		Proxy.EndFrame();
		Proxy.EndFrame();
		Proxy.Enqueue({ { FVector::ZeroVector }, EWaterQueryMode::SurfaceHeight, INDEX_NONE, [&Proxy, Fail](FWaterQueryResponse Response)
		{
			Fail(MoveTemp(Response));
			Proxy.Enqueue({ { FVector::ZeroVector }, EWaterQueryMode::SurfaceHeight, INDEX_NONE, Fail });
		} });
		Proxy.Active.AddDefaulted_GetRef().Slices.Add({ Fail, 0, 1 });
		Proxy.Shutdown();
	});
	FlushRenderingCommands();
	TestEqual(TEXT("No writer, queued, in-flight and reentrant submissions each fail once"), *Failures, 4);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterQueryExitTest, "Water.Query.CancelledFallback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterQueryExitTest::RunTest(const FString& Parameters)
{
	// Engine exit discards queued CPU work before world teardown. Reproduce that on a private ticker so the editor's tickers are untouched.
	FTSTicker Ticker;
	FWaterQueryPromise Promise;
	TFuture<FWaterQueryResponse> Future = Promise.GetFuture();
	FWaterQueryCompleteCallback Complete = MoveTemp(Promise);
	Ticker.AddTicker(TEXT("WaterQueryCancellation"), 0.0f, [Complete = MoveTemp(Complete)](float) mutable
	{
		FWaterQueryResponse Response;
		Response.Status = EWaterQueryStatus::Success;
		Complete(MoveTemp(Response));
		return false;
	});

	TestFalse(TEXT("Moving the completion into the ticker keeps the query pending"), Future.IsReady());
	Ticker.Reset();
	TestTrue(TEXT("Discarded work returns NotServiced"), Future.IsReady() && Future.Consume().Status == EWaterQueryStatus::NotServiced);
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterCPUHeightTest, "Water.Query.CPUHeight", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWaterCPUHeightTest::RunTest(const FString& Parameters)
{
	FScopedCVar<bool> DisableAtlas(TEXT("r.Water.Atlas.Enable"), false, "WaterCPUHeightTest");
	if (WaterAtlasLayout::IsAtlasEnabled())
	{
		AddInfo(TEXT("Skipping CPU height queries because a higher-priority setting keeps r.Water.Atlas.Enable on."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (World == nullptr)
	{
		AddError(TEXT("Could not create the test world."));
		return false;
	}

	ON_SCOPE_EXIT { World->DestroyWorld(false); };
	UWaterQuerySubsystem* Queries = World->GetSubsystem<UWaterQuerySubsystem>();
	AWaterBodyLake* Lake = World->SpawnActor<AWaterBodyLake>(FVector(0, 0, 345), FRotator::ZeroRotator);
	if (Queries == nullptr || Lake == nullptr)
	{
		AddError(TEXT("Missing water queries or test lake."));
		return false;
	}

	// Give the test an isolated query volume independent of editor spline collision cooking.
	const FVector Position(20000, 30000, 345);
	UBoxComponent* Volume = NewObject<UBoxComponent>(Lake);
	if (Volume == nullptr)
	{
		AddError(TEXT("Missing water query volume."));
		return false;
	}

	Volume->SetBoxExtent(FVector(100));
	Volume->SetWorldLocation(Position);
	Volume->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	Volume->SetCollisionResponseToAllChannels(ECR_Overlap);
	Volume->RegisterComponent();

	FPhysScene* Scene = World->GetPhysicsScene();
	if (Scene == nullptr)
	{
		AddError(TEXT("Missing physics scene."));
		return false;
	}

	Scene->ProcessDeferredCreatePhysicsState();

	const FVector Points[] = { Position + FVector(0, 0, 10000), Position + FVector(0, 0, -10000), Position + FVector(1000, 0, 0) };
	FWaterQueryRequest Request{ MakeArrayView(Points, 2), EWaterQueryMode::WaterLevel };
	TFuture<FWaterQueryResponse> Future = Queries->QueryWaterHeight_AnyThread(Request);
	if (!Future.IsReady())
	{
		AddError(TEXT("A game-thread CPU query should not wait for a render frame."));
		return false;
	}

	const FWaterQueryResponse Response = Future.Consume();
	TestTrue(TEXT("The CPU serviced the batch"), Response.Source == EWaterQuerySource::CPU && Response.Status == EWaterQueryStatus::Success);
	const TConstArrayView<float> Heights = Response.GetResults();
	if (Heights.Num() != 2)
	{
		AddError(TEXT("Expected two CPU water levels."));
		return false;
	}

	TestEqual(TEXT("Height above the lake"), Heights[0], 345.0f);
	TestEqual(TEXT("Height below the lake"), Heights[1], 345.0f);

	Request.Points = MakeArrayView(Points);
	Future = Queries->QueryWaterHeight_AnyThread(Request);
	TestTrue(TEXT("A missing body fails the entire request"), Future.IsReady() && Future.Consume().Status == EWaterQueryStatus::NotServiced);

	Request.Points = MakeArrayView(Points, 1);
	Request.ZoneIndex = 12345;
	Future = Queries->QueryWaterHeight_AnyThread(Request);
	TestTrue(TEXT("A different zone cannot supply the result"), Future.IsReady() && Future.Consume().Status == EWaterQueryStatus::NotServiced);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWaterLiveQueryTransitionTest, "Water.Query.AtlasTransitions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FWaterLiveQueryTransitionTest::RunTest(const FString& Parameters)
{
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	UWaterQuerySubsystem* Subsystem = World ? World->GetSubsystem<UWaterQuerySubsystem>() : nullptr;
	IConsoleVariable* AtlasEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Water.Atlas.Enable"));
	if (World == nullptr || Subsystem == nullptr || AtlasEnabled == nullptr)
	{
		AddError(TEXT("Requires a rendering editor world with the Water subsystem."));
		return false;
	}

	// The CPU phase needs collision at the probe. QA-Waterworks has water at the origin.
	if (World->GetMapName() != TEXT("QA-Waterworks"))
	{
		AddInfo(TEXT("Run on QA-Waterworks to exercise live atlas transitions."));
		return true;
	}

	if ((AtlasEnabled->GetFlags() & ECVF_SetByMask) > ECVF_SetByTemp)
	{
		AddInfo(TEXT("Skipping atlas transitions because the console overrides r.Water.Atlas.Enable."));
		return true;
	}

	/** Retains the subsystem and both responses while the test switches the atlas off and back on. */
	struct FState
	{
		TStrongObjectPtr<UWaterQuerySubsystem> Subsystem;
		/** The worker returns a query future. Poll both stages separately so a delayed worker cannot block the game thread. */
		TFuture<TFuture<FWaterQueryResponse>> Submission;
		TFuture<FWaterQueryResponse> Future;
		FWaterQueryPoint Point = FWaterQueryPoint::ZeroVector;
		double PhaseStart = 0.0;
		int32 Phase = 0;
		TOptional<FWaterQueryResponse> CallbackResponse;
		TOptional<FScopedCVar<bool>> AtlasOverride;
		bool bSubmitted = false;
	};

	TSharedRef<FState> State = MakeShared<FState>();
	State->Subsystem.Reset(Subsystem);
	State->PhaseStart = FPlatformTime::Seconds();
	State->AtlasOverride.Emplace(TEXT("r.Water.Atlas.Enable"), true, "WaterQueryTest");
	if (!WaterAtlasLayout::IsAtlasEnabled())
	{
		AddInfo(TEXT("Skipping atlas transitions because the active RHI does not support the configured water atlas."));
		return true;
	}

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, AtlasEnabled]()
	{
		if (GEditor == nullptr)
		{
			AddError(TEXT("Editor unavailable during water query test."));
			return true;
		}

		// A non-realtime editor viewport otherwise leaves the queue without a writer.
		GEditor->RedrawLevelEditingViewports(/*bInvalidateHitProxies=*/false);
		const double Elapsed = FPlatformTime::Seconds() - State->PhaseStart;
		const bool bExpectGPU = State->Phase % 2 == 0;
		if (!State->bSubmitted)
		{
			if (Elapsed < 1.0)
			{
				return false;
			}

			UWaterQuerySubsystem* Queries = State->Subsystem.Get();
			if (Queries == nullptr || AtlasEnabled->GetBool() != bExpectGPU)
			{
				AddError(TEXT("Water query subsystem or atlas override unavailable."));
				return true;
			}

			FWaterQueryRequest Request;
			Request.Points = MakeArrayView(&State->Point, 1);
			State->Submission = Async(EAsyncExecution::ThreadPool, [State, Request]()
			{
				UWaterQuerySubsystem* QuerySubsystem = State->Subsystem.Get();
				if (QuerySubsystem == nullptr)
				{
					return MakeFulfilledPromise<FWaterQueryResponse>(FWaterQueryResponse{}).GetFuture();
				}

				return QuerySubsystem->QueryWaterHeight_AnyThread(Request);
			});

			Request.Mode = EWaterQueryMode::WaterLevel;
			Queries->QueryWaterHeight(Request, [State](FWaterQueryResponse Response)
			{
				check(IsInGameThread());
				State->CallbackResponse = MoveTemp(Response);
			});
			State->bSubmitted = true;
			return false;
		}

		// Keep ticking and enforcing the timeout even if the worker has not started yet.
		if (State->Submission.IsReady())
		{
			State->Future = State->Submission.Consume();
		}

		if (!State->Future.IsReady() || !State->CallbackResponse)
		{
			if (Elapsed < 15.0)
			{
				return false;
			}

			AddError(FString::Printf(TEXT("Query completion timed out in atlas phase %d."), State->Phase));
			State->AtlasOverride.Reset();
			return true;
		}

		const FWaterQueryResponse Response = State->Future.Consume();
		const EWaterQuerySource Expected = bExpectGPU ? EWaterQuerySource::GPU : EWaterQuerySource::CPU;
		TestTrue(TEXT("Future uses the available source"), Response.Source == Expected && Response.Status == EWaterQueryStatus::Success);
		TestTrue(TEXT("Callback uses the available source"), State->CallbackResponse->Source == Expected && State->CallbackResponse->Status == EWaterQueryStatus::Success);
		TestEqual(TEXT("Future result count"), Response.GetResults().Num(), 1);
		TestEqual(TEXT("Callback result count"), State->CallbackResponse->GetResults().Num(), 1);

		if (Response.GetResults().Num() == 1)
		{
			TestTrue(TEXT("Returned water height is finite"), FMath::IsFinite(Response.GetResults()[0]));
		}

		AddInfo(FString::Printf(TEXT("Atlas phase %d (%s): callback and future completed."), State->Phase, bExpectGPU ? TEXT("on") : TEXT("off")));
		++State->Phase;
		if (State->Phase == 3)
		{
			State->AtlasOverride.Reset();
			return true;
		}

		State->bSubmitted = false;
		State->CallbackResponse.Reset();
		State->PhaseStart = FPlatformTime::Seconds();
		State->AtlasOverride.Emplace(TEXT("r.Water.Atlas.Enable"), State->Phase % 2 == 0, "WaterQueryTest");
		return false;
	}));
	return true;
}

#endif
#endif
