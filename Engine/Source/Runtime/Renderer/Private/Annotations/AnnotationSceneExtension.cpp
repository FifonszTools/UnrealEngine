// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnnotationSceneExtension.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"

#include "BatchedElements.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "SceneManagement.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "StateStream/StateStreamRenderInterface.h"
#include "StateStream/StateStreamSceneExtension.h"
#include "TextureResource.h"

IMPLEMENT_SCENE_EXTENSION(FAnnotationSceneExtension);

static_assert(UE::StateStream::Private::TBindsSceneData<UE::StateStream::Annotation::FAnnotationEntity>::value,
	"Without the TEntitySceneDataId specialization the consumer would not gate annotation walks on their binding");

namespace UE::StateStream::Annotation
{
	/** Copies the components of ArrayType's type written this window into the array, keyed by the entity's bound id. */
	template<typename ArrayType>
	static void MirrorDirtyComponents(const FRenderStateStreamConsumer& Consumer, ArrayType& Array)
	{
		using FComponent = typename ArrayType::FData;

		auto WriteView = Array.GetWriteView();
		Consumer.ForeachDirtyComponents([&WriteView](const FComponent& Component, const TRenderConsumerContext<FAnnotationEntity>& Context)
		{
			WriteView[Context.SceneDataId] = Component;
		});
	}
}

static bool ShouldDrawInView(const FViewInfo& View)
{
	return !View.bIsVirtualTexture && View.Family->EngineShowFlags.As<FPrimitiveShowFlags>().BillboardSprites;
}

/** The pass a sprite proxy with editor compositing, which every sprite producer requests, drew in for the view. */
static EAnnotationPass GetPass(const FViewInfo& View)
{
	// FPrimitiveSceneProxy::UseEditorCompositing.
#if WITH_EDITOR
	if (GIsEditor && !View.bIsGameView)
	{
		return EAnnotationPass::EditorPrimitives;
	}
#endif
	return EAnnotationPass::SceneColor;
}

/** FPrimitiveSceneProxy::IsShown and the scene visibility owner rules, for an annotation. */
static bool IsShownInView(
	const FViewInfo& View,
	const SceneData::Annotation::FVisibility& Visibility,
	const SceneData::Annotation::FEditorState* EditorState,
	const SceneData::Annotation::FOwner* Owner)
{
	const FEngineShowFlags& EngineShowFlags = View.Family->EngineShowFlags;

	if (EditorState && EditorState->bDrawOnlyWhenSelected && !EditorState->bSelected)
	{
		return false;
	}

#if WITH_EDITOR
	if (EngineShowFlags.As<FEditorShowFlags>().Game && Visibility.bOwnerEditorOnly)
	{
		return false;
	}

	if (EngineShowFlags.As<FEditorShowFlags>().Editor)
	{
		if (!Visibility.bVisibleInEditor || (Visibility.HiddenEditorViews & View.EditorViewBitflag) != 0)
		{
			return false;
		}

		const bool bCollisionView = EngineShowFlags.As<FViewModeShowFlags>().CollisionVisibility || EngineShowFlags.As<FViewModeShowFlags>().CollisionPawn;
		if (bCollisionView && !Visibility.bCollisionEnabled)
		{
			return false;
		}
	}
	else
#endif
	{
		bool bVisibleInGame = Visibility.bVisibleInGame;
#if WITH_EDITOR
		// "G" mode in an editor viewport hides what the editor hides.
		bVisibleInGame = bVisibleInGame && (View.bIsGameView || !EngineShowFlags.As<FEditorShowFlags>().Game || Visibility.bVisibleInEditor);
#endif
		if (!bVisibleInGame)
		{
			return false;
		}

		if (Visibility.bOnlyOwnerSee || Visibility.bOwnerNoSee)
		{
			const bool bOwnersContain = Owner && View.ViewActor.IsPartOf(Owner->ActorOwners);
			if ((Visibility.bOnlyOwnerSee && !bOwnersContain) || (Visibility.bOwnerNoSee && bOwnersContain))
			{
				return false;
			}
		}
	}

	if (Visibility.RequiredShowFlagIndex != INDEX_NONE && !EngineShowFlags.GetSingleFlag(Visibility.RequiredShowFlagIndex))
	{
		return false;
	}

	if (View.bIsSceneCapture ? Visibility.bHiddenInSceneCapture : Visibility.bVisibleInSceneCaptureOnly)
	{
		return false;
	}

	if (Owner && Owner->OwnerPrimitiveId.IsValid())
	{
		if (View.HiddenPrimitives.Contains(Owner->OwnerPrimitiveId))
		{
			return false;
		}
		if (View.ShowOnlyPrimitives.IsSet() && !View.ShowOnlyPrimitives->Contains(Owner->OwnerPrimitiveId))
		{
			return false;
		}
	}

	return true;
}

static bool IsWithinDrawDistance(const FViewInfo& View, const SceneData::Annotation::FVisibility& Visibility, const FVector& Origin)
{
	const double DistanceSquared = FVector::DistSquared(Origin, View.ViewMatrices.GetViewOrigin());
	if (Visibility.MaxDrawDistance > 0.0f && DistanceSquared > FMath::Square(static_cast<double>(Visibility.MaxDrawDistance)))
	{
		return false;
	}
	return DistanceSquared >= FMath::Square(static_cast<double>(Visibility.MinDrawDistance));
}

/** The legacy sprite proxy's tint rules: subdued, selected and hovered highlights, locked red, actor coloration. */
static FLinearColor GetSpriteColor(
	const FViewInfo& View,
	const SceneData::Annotation::FSprite& Sprite,
	const SceneData::Annotation::FEditorState* EditorState,
	const SceneData::Annotation::FHoverState* HoverState)
{
	const bool bSelected = EditorState && EditorState->bSelected;
	const bool bIndividuallySelected = EditorState && EditorState->bIndividuallySelected;
	const bool bHovered = HoverState && HoverState->bHovered;
#if WITH_EDITOR
	const bool bSubdued = View.bHasSelectedComponents && !bIndividuallySelected;
#else
	const bool bSubdued = false;
#endif

	// Times 10 because the engine highlight colors are tuned for additive blending, which sprites do not use.
	FLinearColor Color = Sprite.Color;
	if (bSubdued)
	{
		Color = FLinearColor::White + (GEngine->GetSubduedSelectionOutlineColor() * GEngine->SelectionHighlightIntensityBillboards * 10);
	}
	else if (bSelected)
	{
		Color = FLinearColor::White + (GEngine->GetSelectedMaterialColor() * GEngine->SelectionHighlightIntensityBillboards * 10);
	}
	else if (bHovered)
	{
		Color = FLinearColor::White + (GEngine->GetHoveredMaterialColor() * GEngine->SelectionHighlightIntensityBillboards * 10);
	}

	if (EditorState && EditorState->bLocked)
	{
		Color = FColor::Red;
	}

	const FLinearColor PrimitiveColor = bSelected ? Color : (EditorState ? EditorState->PrimitiveColor : FLinearColor::White);
	Color.A = 1.0f;

	return View.Family->EngineShowFlags.As<FEditorShowFlags>().ActorColoration ? PrimitiveColor : Color;
}

FAnnotationSceneExtension::FAnnotationSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, AnnotationData(InScene.PrimitiveData.GetLifetimeDomain())
	, Transforms(AnnotationData)
	, Visibilities(AnnotationData)
	, EditorStates(AnnotationData)
	, HoverStates(AnnotationData)
	, Owners(AnnotationData)
	, Sprites(AnnotationData)
{
}

bool FAnnotationSceneExtension::ShouldCreateExtension(FScene& InScene)
{
	return UE::StateStream::IsStateStreamEnabled();
}

bool FAnnotationSceneExtension::HasEditorPrimitives(const FViewInfo& View)
{
	if (GetPass(View) != EAnnotationPass::EditorPrimitives || !ShouldDrawInView(View))
	{
		return false;
	}

	// TODO: We should pass in the SceneRenderer or Scene explicitly and by reference.
	const FScene* RenderScene = View.Family->Scene ? View.Family->Scene->GetRenderScene() : nullptr;
	check(RenderScene);

	const FAnnotationSceneExtension* AnnotationExtension = RenderScene->GetExtensionPtr<FAnnotationSceneExtension>();
	return AnnotationExtension && AnnotationExtension->HasSprites();
}

void FAnnotationSceneExtension::InitExtension(FScene& InScene)
{
	if (FStateStreamSceneExtension* SceneStateStreamExtension = InScene.GetExtensionPtr<FStateStreamSceneExtension>())
	{
		SceneStateStreamExtension->AddStateStreams<UE::StateStream::Annotation::FAnnotationEntity>();
		if (UE::StateStream::GetRenderConsumer(&InScene))
		{
			StateStreamExtension = SceneStateStreamExtension;
		}
	}
}

ISceneExtensionUpdater* FAnnotationSceneExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

ISceneExtensionRenderer* FAnnotationSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	return new FAnnotationSceneExtensionRenderer(InSceneRenderer, *this);
}

void FAnnotationSceneExtension::FUpdater::PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet)
{
	if (SceneExtension.StateStreamExtension)
	{
		SceneExtension.UpdateEntities();
	}
}

void FAnnotationSceneExtension::UpdateEntities()
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Annotation;

	SCOPED_NAMED_EVENT(FAnnotationSceneExtension_UpdateEntities, FColor::Emerald);

	FRenderStateStreamConsumer& Consumer = *UE::StateStream::GetRenderConsumer(&Scene);

	AnnotationData.BeginPreUpdate();
	Consumer.ForeachDeletedEntities([this, &Consumer](const FAnnotationEntity&, const TRenderConsumerContext<FAnnotationEntity>& Context)
	{
		// Created and deleted within one window: never bound (the created walk skips it too).
		const SceneData::FAnnotationId AnnotationId = Context.SceneDataId;
		if (AnnotationId.IsValid())
		{
			AnnotationData.DirtyState.MarkDeleted(AnnotationId);
			Consumer.RemoveRenderData<FAnnotationEntity>(Context.EntityIndex);
		}
	});

	AnnotationData.EndPreUpdate();

	AnnotationData.UnlockAllocations();
	// Free re-marks each id deleted: setting an already set bit leaves the mask's count unchanged, which the iterator checks.
	for (SceneData::FHierarchicalDirtyMask::FSetBitIterator It(AnnotationData.DirtyState.DeletedMask); It; ++It)
	{
		AnnotationData.Free(SceneData::FAnnotationId(It.GetIndex()));
	}

	Consumer.ForeachCreatedEntities([this, &Consumer](const FAnnotationEntity&, const TEntityConsumerContext<FAnnotationEntity>& Context)
	{
		// Created and deleted within one window: never bound, so the deleted walk skipped it as well.
		if (Context.bIsDeleted)
		{
			return;
		}
		const SceneData::FAnnotationId AnnotationId = AnnotationData.Allocate(0);
		Consumer.AddRenderData<FAnnotationEntity>(Context.EntityIndex, AnnotationId.GetIndex());
	});
	AnnotationData.LockAllocations();

	auto Params = AnnotationData.MakeParameters()
		.Write(Transforms)
		.Write(Visibilities)
		.Write(EditorStates)
		.Write(HoverStates)
		.Write(Owners)
		.Write(Sprites)
		.Read(StateStreamExtension->GetConsumerFrame());

	SceneData::AddProcessingTask(Params, [this]
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (MirrorTaskTestHook)
		{
			MirrorTaskTestHook();
		}
#endif

		const auto ConsumerFrame = StateStreamExtension->GetConsumerFrame().GetReadView();
		const FRenderStateStreamConsumer& Consumer = ConsumerFrame->Get();

		MirrorDirtyComponents(Consumer, Transforms);
		MirrorDirtyComponents(Consumer, Visibilities);
		MirrorDirtyComponents(Consumer, EditorStates);
		MirrorDirtyComponents(Consumer, HoverStates);
		MirrorDirtyComponents(Consumer, Owners);
		MirrorDirtyComponents(Consumer, Sprites);
	});

	AnnotationData.EndUpdate();
}

void FAnnotationSceneExtensionRenderer::PreRender(FRDGBuilder& GraphBuilder)
{
	ViewElements.Reset();
	ViewElements.SetNum(Views.Num());

	if (!SceneExtension.HasSprites())
	{
		return;
	}

	for (const FViewInfo& View : Views)
	{
		if (!ShouldDrawInView(View) || !ViewElements.IsValidIndex(View.SceneRendererPrimaryViewId))
		{
			continue;
		}

		// Allocated here: the graph builder's allocator is render thread only.
		FViewElements& Entry = ViewElements[View.SceneRendererPrimaryViewId];
		Entry.Elements = GraphBuilder.AllocObject<FSimpleElementCollector>();

		auto Params = SceneExtension.AnnotationData.MakeParameters()
			.Read(SceneExtension.Sprites)
			.Read(SceneExtension.Transforms)
			.Read(SceneExtension.Visibilities)
			.Read(SceneExtension.EditorStates)
			.Read(SceneExtension.HoverStates)
			.Read(SceneExtension.Owners);

		Entry.BuildTask = SceneData::AddProcessingTask(Params, [this, &View, Elements = Entry.Elements]
		{
			BuildSprites(View, *Elements);
		});
	}
}

const FSimpleElementCollector* FAnnotationSceneExtensionRenderer::GetViewElements(const FViewInfo& View) const
{
	if (!ViewElements.IsValidIndex(View.SceneRendererPrimaryViewId))
	{
		return nullptr;
	}

	const FViewElements& Entry = ViewElements[View.SceneRendererPrimaryViewId];
	if (!Entry.Elements)
	{
		return nullptr;
	}

	Entry.BuildTask.Wait();
	return Entry.Elements->HasAnyPrimitives() ? Entry.Elements : nullptr;
}

const FSimpleElementCollector* FAnnotationSceneExtensionRenderer::GetPassElements(const EAnnotationPass Pass, const FViewInfo& View) const
{
	if (GetPass(View) != Pass)
	{
		return nullptr;
	}
	return GetViewElements(View);
}

bool FAnnotationSceneExtensionRenderer::HasPassElements(const EAnnotationPass Pass, const FViewInfo& View, const ESceneDepthPriorityGroup DepthPriorityGroup) const
{
	const FSimpleElementCollector* Elements = GetPassElements(Pass, View);
	return Elements && Elements->HasPrimitives(DepthPriorityGroup);
}

void FAnnotationSceneExtensionRenderer::DrawInPass(
	const EAnnotationPass Pass,
	FRHICommandList& RHICmdList,
	const FMeshPassProcessorRenderState& DrawRenderState,
	const FSceneView& View,
	const EBlendModeFilter::Type Filter,
	const ESceneDepthPriorityGroup DepthPriorityGroup,
	const uint32 NumInstances,
	const bool bWriteAlphaCoverage) const
{
	const FViewInfo* RendererView = FViewInfo::FromSceneView(View);
	check(RendererView);
	const FSimpleElementCollector* Elements = GetPassElements(Pass, *RendererView);
	if (Elements)
	{
		Elements->DrawBatchedElements(RHICmdList, DrawRenderState, View, Filter, DepthPriorityGroup, NumInstances, bWriteAlphaCoverage);
	}
}

void FAnnotationSceneExtensionRenderer::BuildSprites(const FViewInfo& View, FSimpleElementCollector& OutElements) const
{
	using namespace UE::StateStream::Annotation;

	const FAnnotationSceneExtension::FAnnotationDataManager& AnnotationData = SceneExtension.AnnotationData;
	const FMatrix& ViewToClip = View.ViewMatrices.GetViewToClip();
	const bool bIsPerspective = ViewToClip.M[3][3] != 1.0f;
	const float ZoomFactor = FMath::Min<float>(ViewToClip.M[0][0], ViewToClip.M[1][1]);
	const FVisibilityComponent DefaultVisibility;

	const auto SpriteView = SceneExtension.Sprites.GetReadView();
	const auto TransformView = SceneExtension.Transforms.GetReadView();
	const auto VisibilityView = SceneExtension.Visibilities.GetReadView();
	const auto EditorStateView = SceneExtension.EditorStates.GetReadView();
	const auto HoverStateView = SceneExtension.HoverStates.GetReadView();
	const auto OwnerView = SceneExtension.Owners.GetReadView();

	const auto SpriteFilter = AnnotationData.MakeFilter().All(SceneExtension.Sprites);
	for (const SceneData::FAnnotationId AnnotationId : AnnotationData.GetIdView(SpriteFilter))
	{
		const FSpriteComponent& Sprite = SpriteView[AnnotationId];
		const FTexture* TextureResource = Sprite.Texture ? Sprite.Texture->GetResource() : nullptr;
		if (!TextureResource || !TransformView.Contains(AnnotationId))
		{
			continue;
		}

		const FTransform& Transform = TransformView[AnnotationId].Transform;
		const FVector Origin = Transform.GetLocation();
		const FVisibilityComponent& Visibility = VisibilityView.Contains(AnnotationId) ? VisibilityView[AnnotationId] : DefaultVisibility;
		const FEditorStateComponent* EditorState = EditorStateView.Contains(AnnotationId) ? &EditorStateView[AnnotationId] : nullptr;
		const FOwnerComponent* Owner = OwnerView.Contains(AnnotationId) ? &OwnerView[AnnotationId] : nullptr;

		if (!IsShownInView(View, Visibility, EditorState, Owner) || !IsWithinDrawDistance(View, Visibility, Origin))
		{
			continue;
		}

#if WITH_EDITOR
		if (GIsEditor && View.SpriteCategoryVisibility.IsValidIndex(Sprite.SpriteCategoryIndex) && !View.SpriteCategoryVisibility[Sprite.SpriteCategoryIndex])
		{
			continue;
		}
#endif

		const float UL = Sprite.UVSize.X == 0.0f ? static_cast<float>(TextureResource->GetSizeX()) : Sprite.UVSize.X;
		const float VL = Sprite.UVSize.Y == 0.0f ? static_cast<float>(TextureResource->GetSizeY()) : Sprite.UVSize.Y;
		const float Scale = Sprite.Scale * static_cast<float>(Transform.GetMaximumAxisScale());
		float SizeX = Scale * UL;
		float SizeY = Scale * VL;

		// Screen size scaling only ever shrinks, and only in perspective views.
		if (Sprite.bScreenSizeScaled && bIsPerspective && ZoomFactor != 0.0f)
		{
			const float Radius = static_cast<float>(View.WorldToScreen(Origin).W) * (Sprite.ScreenSize / ZoomFactor);
			if (Radius < 1.0f)
			{
				SizeX *= Radius;
				SizeY *= Radius;
			}
		}

		if (!View.ViewFrustum.IntersectSphere(Origin, 0.5f * UE_SQRT_2 * FMath::Max(SizeX, SizeY)))
		{
			continue;
		}

		OutElements.SetHitProxy(Owner ? Owner->HitProxyId : FHitProxyId());
		OutElements.DrawSprite(
			Origin,
			SizeX,
			SizeY,
			TextureResource,
			GetSpriteColor(View, Sprite, EditorState, HoverStateView.Contains(AnnotationId) ? &HoverStateView[AnnotationId] : nullptr),
			Visibility.bDepthTest ? SDPG_World : SDPG_Foreground,
			Sprite.UV.X,
			UL,
			Sprite.UV.Y,
			VL,
			SE_BLEND_Masked,
			Sprite.OpacityMaskRefVal);
	}
}

#if WITH_EDITOR
void FAnnotationSceneExtensionRenderer::DrawHitProxies(FRHICommandList& RHICmdList, const FMeshPassProcessorRenderState& DrawRenderState, const FViewInfo& View) const
{
	const FSimpleElementCollector* Elements = GetViewElements(View);
	if (!Elements)
	{
		return;
	}

	Elements->DrawBatchedElements(RHICmdList, DrawRenderState, View, EBlendModeFilter::All, SDPG_World);
	Elements->DrawBatchedElements(RHICmdList, DrawRenderState, View, EBlendModeFilter::All, SDPG_Foreground);
}
#endif
