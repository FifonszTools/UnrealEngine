// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BatchedElements.h"
#include "SceneData.h"
#include "SceneData/SceneDataId.h"
#include "SceneExtensions.h"
#include "StateStream/Annotation/AnnotationComponents.h"
#include "StateStream/Annotation/AnnotationEntity.h"
#include "StateStream/RenderStateStreamConsumer.h"
#include "Tasks/Task.h"

class FRDGBuilder;
class FRHICommandList;
class FSimpleElementCollector;
class FStateStreamSceneExtension;
class FViewInfo;
struct FMeshPassProcessorRenderState;

/** Where a view's annotations draw: where the sprite proxies they replace drew. */
enum class EAnnotationPass : uint8
{
	/** The editor primitive layer of the authoring overlay: views that composite editor primitives. */
	EditorPrimitives,

	/** Scene colour, through the base pass and the depth prepass: every other view. */
	SceneColor,
};

namespace SceneData
{
	/** Renderer-side id of an annotation entity, stable for as long as the entity lives in the scene. */
	class FAnnotationId : public TId<FAnnotationId>
	{
	public:
		using TId::TId;
	};

	/**
	 * Renderer data representation, in this case just happens to be a 1:1 alias to the interface types.
	 * Aliasing the interface (StateStream) components in this direction is fine since it is an implementation detail inside the Renderer & can be refactored at any time.
	 */
	namespace Annotation
	{
		using FTransform = UE::StateStream::Annotation::FTransformComponent;
		using FVisibility = UE::StateStream::Annotation::FVisibilityComponent;
		using FEditorState = UE::StateStream::Annotation::FEditorStateComponent;
		using FHoverState = UE::StateStream::Annotation::FHoverStateComponent;
		using FOwner=UE::StateStream::Annotation::FOwnerComponent;
		using FSprite = UE::StateStream::Annotation::FSpriteComponent;
	}
}

/**
 * Set up the state stream consumer ID type association such that it can create a mapping to/from state stream entity ID.
 */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::Annotation::FAnnotationEntity, SceneData::FAnnotationId);

/**
 * Renderer side of scene annotations.
 * Responsible for translating / transferring the interpolated state stream data into an internal representation (SceneData in the common case).
 * Since this extension introduces a new entity type (annotations) it owns the data manager for this scene data type and manages the lifetime.
 * The FAnnotationSceneExtensionRenderer is responsible for rendering the annotations and contains all renderer transient data.
 */
class FAnnotationSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FAnnotationSceneExtension);

public:
	explicit FAnnotationSceneExtension(FScene& InScene);

	static bool ShouldCreateExtension(FScene& InScene);

	/**
	 * Whether the view's editor primitive layer has annotations to draw, for FSceneRenderer::ShouldCompositeEditorPrimitives.
	 * Decided from the view, not its built elements: the mobile renderer asks before PreRender, to choose its render targets.
	 */
	static bool HasEditorPrimitives(const FViewInfo& View);

	//~ Begin ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionUpdater* CreateUpdater() override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	//~ End ISceneExtension interface

private:
	friend class FAnnotationSceneExtensionRenderer;

	class FUpdater : public ISceneExtensionUpdater
	{
		DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FAnnotationSceneExtension);

	public:
		explicit FUpdater(FAnnotationSceneExtension& InSceneExtension)
			: SceneExtension(InSceneExtension)
		{
		}

		//~ Begin ISceneExtensionUpdater interface
		virtual void PreSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePreUpdateChangeSet& ChangeSet) override;
		//~ End ISceneExtensionUpdater interface

	private:
		FAnnotationSceneExtension& SceneExtension;
	};

	/**
	 * Applies the consumer window's deletes and creates, then launches a task mirroring the components written in the window.
	 * The task declares its read of the consumer frame, so the frame's garbage collection waits for it.
	 */
	void UpdateEntities();

	bool HasSprites() const
	{
		return Sprites.GetReadView().GetValidMask().CountSetBits() > 0;
	}

	using FAnnotationDataManager = SceneData::TDataManager<SceneData::FAnnotationId>;

	/** Declared before the arrays, which register with it on construction. */
	FAnnotationDataManager AnnotationData;
	FAnnotationDataManager::TDataArraySparse<SceneData::Annotation::FTransform> Transforms;
	FAnnotationDataManager::TDataArraySparse<SceneData::Annotation::FVisibility> Visibilities;
	FAnnotationDataManager::TDataArraySparse<SceneData::Annotation::FEditorState> EditorStates;
	/** Only the annotations the editor hovers or has hovered */
	FAnnotationDataManager::TDataArraySparse<SceneData::Annotation::FHoverState> HoverStates;
	FAnnotationDataManager::TDataArraySparse<SceneData::Annotation::FOwner> Owners;
	FAnnotationDataManager::TDataArraySparse<SceneData::Annotation::FSprite> Sprites;

	/** Lives as long as the scene. Null when the scene consumes no streams. */
	FStateStreamSceneExtension* StateStreamExtension = nullptr;

#if WITH_DEV_AUTOMATION_TESTS
	friend struct FAnnotationSceneExtensionTestAccess;
	/** Runs first in the mirror task, so a test can hold the task while the rest of the scene update runs. Set between scene updates. */
	TFunction<void()> MirrorTaskTestHook;
#endif
};

/**
 * Draws annotations in the hit proxy pass and in the passes the sprite proxies they replace drew in. Builds each view's elements once
 * per scene render, in a task launched from PreRender. Views are looked up by FViewInfo::SceneRendererPrimaryViewId; a view derived from a renderer view
 * (FViewInfo::FromSceneView) draws that view's annotations.
 */
class FAnnotationSceneExtensionRenderer : public ISceneExtensionRenderer
{
	DECLARE_SCENE_EXTENSION_RENDERER(FAnnotationSceneExtensionRenderer, FAnnotationSceneExtension);

public:
	FAnnotationSceneExtensionRenderer(FSceneRendererBase& InSceneRenderer, FAnnotationSceneExtension& InSceneExtension)
		: ISceneExtensionRenderer(InSceneRenderer)
		, SceneExtension(InSceneExtension)
	{
	}

	//~ Begin ISceneExtensionRenderer interface
	virtual void PreRender(FRDGBuilder& GraphBuilder) override;
	//~ End ISceneExtensionRenderer interface

#if WITH_EDITOR
	/** Called next to the hit proxy pass's simple element collector draws, with the same render state; draws the view's annotations whichever pass renders them. */
	void DrawHitProxies(FRHICommandList& RHICmdList, const FMeshPassProcessorRenderState& DrawRenderState, const FViewInfo& View) const;
#endif

	/** Whether DrawInPass would draw anything for the view and depth priority group. For setup-time decisions. */
	bool HasPassElements(EAnnotationPass Pass, const FViewInfo& View, ESceneDepthPriorityGroup DepthPriorityGroup) const;

	/** Called next to the pass's own simple element draw, with the same arguments; draws only when the view routes its annotations to Pass. */
	void DrawInPass(
		EAnnotationPass Pass,
		FRHICommandList& RHICmdList,
		const FMeshPassProcessorRenderState& DrawRenderState,
		const FSceneView& View,
		EBlendModeFilter::Type Filter,
		ESceneDepthPriorityGroup DepthPriorityGroup,
		uint32 NumInstances = 1,
		bool bWriteAlphaCoverage = false) const;

private:
	struct FViewElements
	{
		/** Allocated on the graph builder, so it outlives every pass drawing it. */
		FSimpleElementCollector* Elements = nullptr;
		UE::Tasks::FTask BuildTask;
	};

	/** The view's elements once built, or null when it draws none. Waits for the build task. */
	const FSimpleElementCollector* GetViewElements(const FViewInfo& View) const;
	const FSimpleElementCollector* GetPassElements(EAnnotationPass Pass, const FViewInfo& View) const;
	void BuildSprites(const FViewInfo& View, FSimpleElementCollector& OutElements) const;

	/** Non-const only to declare the build tasks' read access, which takes the data manager mutably. */
	FAnnotationSceneExtension& SceneExtension;

	/** Indexed by FViewInfo::SceneRendererPrimaryViewId. */
	TArray<FViewElements, SceneRenderingAllocator> ViewElements;
};
