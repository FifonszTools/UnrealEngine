// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "MeshPassProcessorRenderState.h"
#include "SimpleElementBlendMode.h"

#include "TestHarness.h"

namespace UE::RenderScene::Tests
{

// Batched elements and mesh pass processors keep these values; they must not change with the move out of Renderer and Engine
static_assert(SE_BLEND_Opaque == 0);
static_assert(SE_BLEND_RGBA_MASK_START == 14);
static_assert(SE_BLEND_RGBA_MASK_END == SE_BLEND_RGBA_MASK_START + 31);
static_assert(SE_BLEND_MAX == SE_BLEND_RGBA_MASK_END + 1);
static_assert(sizeof(ESimpleElementBlendMode) == sizeof(int));

TEST_CASE("RenderScene::MeshPassProcessorRenderState::Defaults", "[RenderScene][Smoke]")
{
	const FMeshPassProcessorRenderState State;
	CHECK(State.GetBlendState() == nullptr);
	CHECK(State.GetDepthStencilState() == nullptr);
	CHECK(State.GetDepthStencilAccess() == FExclusiveDepthStencil::DepthRead_StencilRead);
	CHECK(State.GetStencilRef() == 0u);
}

TEST_CASE("RenderScene::MeshPassProcessorRenderState::Setters", "[RenderScene][Smoke]")
{
	// No RHI here: the states are only compared by address. Released references go to the RHI's deferred delete list.
	const TRefCountPtr<FRHIBlendState> BlendState = new FRHIBlendState();
	const TRefCountPtr<FRHIDepthStencilState> DepthStencilState = new FRHIDepthStencilState();

	FMeshPassProcessorRenderState State;
	State.SetBlendState(BlendState);
	State.SetStencilRef(3);
	State.SetDepthStencilAccess(FExclusiveDepthStencil::DepthWrite_StencilWrite);
	CHECK(State.GetBlendState() == BlendState.GetReference());
	CHECK(State.GetStencilRef() == 3u);
	CHECK(State.GetDepthStencilAccess() == FExclusiveDepthStencil::DepthWrite_StencilWrite);

	SECTION("SetDepthStencilState resets the stencil ref")
	{
		State.SetDepthStencilState(DepthStencilState);
		CHECK(State.GetDepthStencilState() == DepthStencilState.GetReference());
		CHECK(State.GetStencilRef() == 0u);

		State.SetStencilRef(7);
		CHECK(State.GetStencilRef() == 7u);
	}

	SECTION("Copies keep every value")
	{
		State.SetDepthStencilState(DepthStencilState);
		State.SetStencilRef(5);
		const FMeshPassProcessorRenderState Copy(State);
		CHECK(Copy.GetBlendState() == BlendState.GetReference());
		CHECK(Copy.GetDepthStencilState() == DepthStencilState.GetReference());
		CHECK(Copy.GetStencilRef() == 5u);
		CHECK(Copy.GetDepthStencilAccess() == FExclusiveDepthStencil::DepthWrite_StencilWrite);
	}

	SECTION("ApplyToPSO writes the blend and depth-stencil states only")
	{
		State.SetDepthStencilState(DepthStencilState);

		FGraphicsPipelineStateInitializer GraphicsPSOInit;
		GraphicsPSOInit.PrimitiveType = PT_LineList;
		State.ApplyToPSO(GraphicsPSOInit);
		CHECK(GraphicsPSOInit.BlendState == BlendState.GetReference());
		CHECK(GraphicsPSOInit.DepthStencilState == DepthStencilState.GetReference());
		CHECK(GraphicsPSOInit.PrimitiveType == PT_LineList);
		CHECK(GraphicsPSOInit.RasterizerState == nullptr);
	}
}

} // namespace UE::RenderScene::Tests

#endif // WITH_LOW_LEVEL_TESTS
