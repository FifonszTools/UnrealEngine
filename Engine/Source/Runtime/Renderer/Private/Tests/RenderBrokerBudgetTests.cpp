// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "GameTime.h"
#include "Misc/AutomationTest.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "ShowFlags.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRenderBrokerOfferBudgetTest, "System.Renderer.RenderResourceBudget.OfferPreservesUnbudgetedRequests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FRenderBrokerOfferBudgetTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Requests;
	ENQUEUE_RENDER_COMMAND(TestOfferBudget)([this](FRHICommandListImmediate& RHICmdList)
	{
		const FName Endpoint(TEXT("OfferBudgetTest"));
		const FName Output(TEXT("Color"));
		TSharedRef<FRequest> Budgeted = MakeShared<FRequest>();
		Budgeted->Endpoint = Endpoint;
		Budgeted->OutputBudget = MakeShared<FOutputResourceBudget, ESPMode::ThreadSafe>(0);
		TSharedRef<FRequest> Unbudgeted = MakeShared<FRequest>();
		Unbudgeted->Endpoint = Endpoint;

		FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(nullptr, nullptr, FEngineShowFlags(ESFIM_Game))
			.SetTime(FGameTime::GetTimeSinceAppStart()));
		FSceneViewInitOptions ViewOptions;
		ViewOptions.ViewFamily = &Family;
		const FIntRect Rect(0, 0, 16, 16);
		ViewOptions.SetViewRectangle(Rect);
		ViewOptions.ViewRotationMatrix = FMatrix::Identity;
		ViewOptions.ProjectionMatrix = FMatrix::Identity;
		FSceneView* View = new FSceneView(ViewOptions);
		Family.Views.Add(View);
		Family.RenderRequests.Add(Budgeted);
		Family.RenderRequests.Add(Unbudgeted);

		FBroker Broker(Family);
		FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("OfferBudgetTest"));
		const TConstArrayView<const FRequest*> Offered = Broker.Offer(*View, { .EndpointName = Endpoint, .PrimaryOutput = Output, .Access = ERenderEndpointAccess::Public });
		TestEqual(TEXT("Both requests are offered"), Offered.Num(), 2);
		for (const FRequest* Served : Offered)
		{
			const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(Rect.Size(), PF_R32_UINT,
				FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV);
			FOutputTextureMapping Mapping;
			if (Broker.MapOutputTexture(GraphBuilder, *Served, Output, FScreenPassTextureViewport(Rect.Size(), Rect), Desc, Mapping))
			{
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Mapping.Output.Texture), 0u);
				FResponseBuilder Response;
				Response.Textures.Add({ .Name = Output, .Texture = Mapping.Output, .Flags = EResourceExportFlags::TransformApplied });
				Broker.Respond(GraphBuilder, *Served, MoveTemp(Response));
			}
		}
		Broker.Finish(GraphBuilder);
		GraphBuilder.Execute();

		const FResponseHandle NativeResponse = Unbudgeted->DequeueResponse();
		const FResponseHandle CaptureResponse = Budgeted->DequeueResponse();
		if (TestTrue(TEXT("Native response returned"), bool(NativeResponse)))
		{
			TestEqual(TEXT("Native request succeeds"), NativeResponse->ResultCode, EResultCode::Ok);
			TestEqual(TEXT("Native request receives its texture"), NativeResponse->Textures.Num(), 1);
		}
		if (TestTrue(TEXT("Capture response returned"), bool(CaptureResponse)))
		{
			TestEqual(TEXT("Capture is still subject to its own budget"), CaptureResponse->ResultCode, EResultCode::Unavailable);
			TestTrue(TEXT("Rejected capture receives no textures"), CaptureResponse->Textures.IsEmpty());
		}
	});
	FlushRenderingCommands();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRenderBrokerBudgetAccountingTest, "System.Renderer.RenderResourceBudget.AccountingAndLifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FRenderBrokerBudgetAccountingTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Requests;

	// EstimateTextureBytes: valid descriptors and invalid-descriptor rejection.
	{
		uint64 Bytes = 0;
		const uint32 NumGPUs = FMath::Max<uint32>(FPlatformMath::CountBits(FRHIGPUMask::All().GetNative()), 1u);
		const FRDGTextureDesc Tex2D = FRDGTextureDesc::Create2D(FIntPoint(16, 8), PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource);
		TestTrue(TEXT("2D RGBA8 estimate succeeds"), FOutputResourceBudget::EstimateTextureBytes(Tex2D, Bytes));
		TestTrue(TEXT("2D RGBA8 estimate covers at least logical pixel bytes"), Bytes >= uint64(16 * 8 * 4) * NumGPUs);

		const FRDGTextureDesc CubeMips = FRDGTextureDesc::CreateCube(4, PF_R32_FLOAT, FClearValueBinding::None, TexCreate_ShaderResource, 3);
		TestTrue(TEXT("Cube with mips estimate succeeds"), FOutputResourceBudget::EstimateTextureBytes(CubeMips, Bytes));
		TestTrue(TEXT("Cube with mips estimate covers at least logical pixel bytes"), Bytes >= uint64((4 * 4 + 2 * 2 + 1 * 1) * 4 * 6) * NumGPUs);

		FRDGTextureDesc BadExtent = Tex2D;
		BadExtent.Extent = FIntPoint(0, 8);
		TestFalse(TEXT("Zero extent rejected"), FOutputResourceBudget::EstimateTextureBytes(BadExtent, Bytes));

		FRDGTextureDesc BadFormat = Tex2D;
		BadFormat.Format = PF_MAX;
		TestFalse(TEXT("Out-of-range pixel format rejected"), FOutputResourceBudget::EstimateTextureBytes(BadFormat, Bytes));
	}

	const FName Endpoint(TEXT("BudgetAccountingTest"));
	const FName Output(TEXT("Color"));
	const FName BufferOutput(TEXT("Data"));
	const FIntRect Rect(0, 0, 16, 16);
	const FRDGTextureDesc TestTexDesc = FRDGTextureDesc::Create2D(Rect.Size(), PF_R32_UINT,
		FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV);
	uint64 TexBytes = 0;
	TestTrue(TEXT("Test texture estimate succeeds"), FOutputResourceBudget::EstimateTextureBytes(TestTexDesc, TexBytes));
	const uint64 BufBytes = 256;

	// 1. Mapped texture is charged once (not again at Respond).
	ENQUEUE_RENDER_COMMAND(TestBudgetMappedOnce)([this, Endpoint, Output, Rect, TexBytes](FRHICommandListImmediate& RHICmdList)
	{
		TSharedRef<FOutputResourceBudget, ESPMode::ThreadSafe> Budget = MakeShared<FOutputResourceBudget, ESPMode::ThreadSafe>(TexBytes);
		TSharedRef<FRequest> Req = MakeShared<FRequest>();
		Req->Endpoint = Endpoint;
		Req->OutputBudget = Budget;
		Req->CreateDefaultResponsePool(1);

		FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(nullptr, nullptr, FEngineShowFlags(ESFIM_Game))
			.SetTime(FGameTime::GetTimeSinceAppStart()));
		FSceneViewInitOptions ViewOptions;
		ViewOptions.ViewFamily = &Family;
		ViewOptions.SetViewRectangle(Rect);
		ViewOptions.ViewRotationMatrix = FMatrix::Identity;
		ViewOptions.ProjectionMatrix = FMatrix::Identity;
		FSceneView* View = new FSceneView(ViewOptions);
		Family.Views.Add(View);
		Family.RenderRequests.Add(Req);

		FBroker Broker(Family);
		FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("BudgetMappedOnceTest"));
		const TConstArrayView<const FRequest*> Offered = Broker.Offer(*View, { .EndpointName = Endpoint, .PrimaryOutput = Output, .Access = ERenderEndpointAccess::Public });
		if (TestTrue(TEXT("Budgeted request offered"), Offered.Num() == 1 && Offered[0] == &Req.Get()))
		{
			const FRequest* Served = Offered[0];
			const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(Rect.Size(), PF_R32_UINT,
				FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV);
			FOutputTextureMapping Mapping;
			if (TestTrue(TEXT("MapOutputTexture fits exact texture budget"),
				Broker.MapOutputTexture(GraphBuilder, *Served, Output, FScreenPassTextureViewport(Rect.Size(), Rect), Desc, Mapping)))
			{
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Mapping.Output.Texture), 0u);
				FResponseBuilder Response;
				Response.Textures.Add({ .Name = Output, .Texture = Mapping.Output, .Flags = EResourceExportFlags::TransformApplied });
				Broker.Respond(GraphBuilder, *Served, MoveTemp(Response));
			}
		}
		Broker.Finish(GraphBuilder);
		GraphBuilder.Execute();

		const FResponseHandle Resp = Req->DequeueResponse();
		if (TestTrue(TEXT("Mapped response returned"), bool(Resp)))
		{
			TestEqual(TEXT("Mapped texture not double-charged at Respond"), Resp->ResultCode, EResultCode::Ok);
			TestEqual(TEXT("Mapped texture present"), Resp->Textures.Num(), 1);
		}
	});
	FlushRenderingCommands();

	// 2. Deferred-size buffers are rejected when a request is budgeted (deferred RDG mode only; immediate mode finalizes eagerly).
	if (!FRDGBuilder::IsImmediateMode())
	{
		ENQUEUE_RENDER_COMMAND(TestBudgetDeferredBuffer)([this, Endpoint, Output, BufferOutput, Rect](FRHICommandListImmediate& RHICmdList)
		{
			TSharedRef<FOutputResourceBudget, ESPMode::ThreadSafe> Budget = MakeShared<FOutputResourceBudget, ESPMode::ThreadSafe>(1024 * 1024);
			TSharedRef<FRequest> Req = MakeShared<FRequest>();
			Req->Endpoint = Endpoint;
			Req->OutputBudget = Budget;
			Req->CreateDefaultResponsePool(1);

			FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(nullptr, nullptr, FEngineShowFlags(ESFIM_Game))
				.SetTime(FGameTime::GetTimeSinceAppStart()));
			FSceneViewInitOptions ViewOptions;
			ViewOptions.ViewFamily = &Family;
			ViewOptions.SetViewRectangle(Rect);
			ViewOptions.ViewRotationMatrix = FMatrix::Identity;
			ViewOptions.ProjectionMatrix = FMatrix::Identity;
			FSceneView* View = new FSceneView(ViewOptions);
			Family.Views.Add(View);
			Family.RenderRequests.Add(Req);

			FBroker Broker(Family);
			FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("BudgetDeferredBufferTest"));
			const TConstArrayView<const FRequest*> Offered = Broker.Offer(*View, { .EndpointName = Endpoint, .PrimaryOutput = Output, .Access = ERenderEndpointAccess::Public });
			if (TestTrue(TEXT("Deferred buffer request offered"), Offered.Num() == 1 && Offered[0] == &Req.Get()))
			{
				const FRequest* Served = Offered[0];
				FRDGBufferRef DeferredBuf = GraphBuilder.CreateBuffer(
					FRDGBufferDesc::CreateStructuredDesc(4, 1),
					TEXT("DeferredTestBuf"),
					[]() { return 16u; });
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(DeferredBuf), 0u);
				FResponseBuilder Response;
				Response.Buffers.Add({ .Name = BufferOutput, .Buffer = DeferredBuf, .Flags = EResourceExportFlags::None });
				Broker.Respond(GraphBuilder, *Served, MoveTemp(Response));
			}
			Broker.Finish(GraphBuilder);
			GraphBuilder.Execute();

			const FResponseHandle Resp = Req->DequeueResponse();
			if (TestTrue(TEXT("Deferred buffer response returned"), bool(Resp)))
			{
				TestEqual(TEXT("Deferred-size buffer fails with Unavailable"), Resp->ResultCode, EResultCode::Unavailable);
				TestTrue(TEXT("Rejected deferred buffer response has no buffers"), Resp->Buffers.IsEmpty());
			}
		});
		FlushRenderingCommands();
	}

	// 3. Partial failure keeps its reservation alive until response retirement, then refunds the budget.
	{
		TSharedRef<FOutputResourceBudget, ESPMode::ThreadSafe> Budget = MakeShared<FOutputResourceBudget, ESPMode::ThreadSafe>(TexBytes);

		auto RunWithTextureAndBuffer = [Endpoint, Output, BufferOutput, Rect, BufBytes](
			FRHICommandListImmediate& RHICmdList, const TSharedRef<FRequest>& Request, bool bIncludeBuffer)
		{
			FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(nullptr, nullptr, FEngineShowFlags(ESFIM_Game))
				.SetTime(FGameTime::GetTimeSinceAppStart()));
			FSceneViewInitOptions ViewOptions;
			ViewOptions.ViewFamily = &Family;
			ViewOptions.SetViewRectangle(Rect);
			ViewOptions.ViewRotationMatrix = FMatrix::Identity;
			ViewOptions.ProjectionMatrix = FMatrix::Identity;
			FSceneView* View = new FSceneView(ViewOptions);
			Family.Views.Add(View);
			Family.RenderRequests.Add(Request);

			FBroker Broker(Family);
			FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("BudgetPartialFailureTest"));
			for (const FRequest* Served : Broker.Offer(*View, { .EndpointName = Endpoint, .PrimaryOutput = Output, .Access = ERenderEndpointAccess::Public }))
			{
				const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(Rect.Size(), PF_R32_UINT,
					FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV);
				FRDGTextureRef Tex = GraphBuilder.CreateTexture(Desc, TEXT("TestTex"));
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Tex), 0u);

				FResponseBuilder Response;
				Response.Textures.Add({ .Name = Output, .Texture = FScreenPassTexture(Tex, Rect), .Flags = EResourceExportFlags::None });
				if (bIncludeBuffer)
				{
					FRDGBufferRef Buf = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, uint32(BufBytes / 4)), TEXT("TestBuf"));
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Buf), 0u);
					Response.Buffers.Add({ .Name = BufferOutput, .Buffer = Buf, .Flags = EResourceExportFlags::None });
				}
				Broker.Respond(GraphBuilder, *Served, MoveTemp(Response));
			}
			Broker.Finish(GraphBuilder);
			GraphBuilder.Execute();
		};

		ENQUEUE_RENDER_COMMAND(TestBudgetPartialFailure)([this, Budget, Endpoint, RunWithTextureAndBuffer](FRHICommandListImmediate& RHICmdList)
		{
			TSharedRef<FRequest> First = MakeShared<FRequest>();
			First->Endpoint = Endpoint;
			First->OutputBudget = Budget;
			First->CreateDefaultResponsePool(1);

			TSharedRef<FRequest> Second = MakeShared<FRequest>();
			Second->Endpoint = Endpoint;
			Second->OutputBudget = Budget;
			Second->CreateDefaultResponsePool(1);

			RunWithTextureAndBuffer(RHICmdList, First, true);
			FResponseHandle FailedResp = First->DequeueResponse();
			if (TestTrue(TEXT("Failed response returned"), bool(FailedResp)))
			{
				TestEqual(TEXT("Second output over budget fails response"), FailedResp->ResultCode, EResultCode::Unavailable);
			}

			// While FailedResp is still held, its texture charge remains reserved so Second cannot fit.
			RunWithTextureAndBuffer(RHICmdList, Second, false);
			FResponseHandle BlockedResp = Second->DequeueResponse();
			if (TestTrue(TEXT("Blocked response returned"), bool(BlockedResp)))
			{
				TestEqual(TEXT("Blocked while failed response holds reservation"), BlockedResp->ResultCode, EResultCode::Unavailable);
			}

			// Retire both failed responses; their RecycleRenderResponse commands will release the reservation.
			FailedResp = FResponseHandle();
			BlockedResp = FResponseHandle();
		});
		FlushRenderingCommands();

		// Now that the queued recycle render commands have executed, the full budget is available again.
		ENQUEUE_RENDER_COMMAND(TestBudgetPartialFailureRecovery)([this, Budget, Endpoint, RunWithTextureAndBuffer](FRHICommandListImmediate& RHICmdList)
		{
			TSharedRef<FRequest> Third = MakeShared<FRequest>();
			Third->Endpoint = Endpoint;
			Third->OutputBudget = Budget;
			Third->CreateDefaultResponsePool(1);

			RunWithTextureAndBuffer(RHICmdList, Third, false);
			const FResponseHandle RecoveredResp = Third->DequeueResponse();
			if (TestTrue(TEXT("Recovered response returned"), bool(RecoveredResp)))
			{
				TestEqual(TEXT("Budget refunded after failed response retired"), RecoveredResp->ResultCode, EResultCode::Ok);
				TestEqual(TEXT("Recovered response receives its texture"), RecoveredResp->Textures.Num(), 1);
			}
		});
		FlushRenderingCommands();
	}

	// 4. Budgeted requests with an empty response pool are rejected with BadRequest.
	ENQUEUE_RENDER_COMMAND(TestBudgetPoolValidation)([this, Output](FRHICommandListImmediate& RHICmdList)
	{
		const FName PoolEndpoint(TEXT("BudgetPoolValidationTest"));
		const FIntRect SmallRect(0, 0, 8, 8);

		TSharedRef<FRequest> ZeroPoolReq = MakeShared<FRequest>();
		ZeroPoolReq->Endpoint = PoolEndpoint;
		ZeroPoolReq->OutputBudget = MakeShared<FOutputResourceBudget, ESPMode::ThreadSafe>(1024 * 1024);
		ZeroPoolReq->CreateDefaultResponsePool(0);

		FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(nullptr, nullptr, FEngineShowFlags(ESFIM_Game))
			.SetTime(FGameTime::GetTimeSinceAppStart()));
		FSceneViewInitOptions ViewOptions;
		ViewOptions.ViewFamily = &Family;
		ViewOptions.SetViewRectangle(SmallRect);
		ViewOptions.ViewRotationMatrix = FMatrix::Identity;
		ViewOptions.ProjectionMatrix = FMatrix::Identity;
		FSceneView* View = new FSceneView(ViewOptions);
		Family.Views.Add(View);
		Family.RenderRequests.Add(ZeroPoolReq);

		FBroker Broker(Family);
		FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("BudgetPoolValidationTest"));
		const TConstArrayView<const FRequest*> Offered = Broker.Offer(*View, { .EndpointName = PoolEndpoint, .PrimaryOutput = Output, .Access = ERenderEndpointAccess::Public });
		TestTrue(TEXT("Budgeted request with empty pool is not offered"), Offered.IsEmpty());
		const FPendingResponse* Pending = Broker.GetPendingResponse(*ZeroPoolReq);
		if (TestNotNull(TEXT("Empty-pool budgeted request has pending error response"), Pending))
		{
			TestEqual(TEXT("Empty-pool budgeted request fails with BadRequest"), Pending->ResultCode, EResultCode::BadRequest);
		}
		Broker.Finish(GraphBuilder);
		GraphBuilder.Execute();
	});
	FlushRenderingCommands();

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
