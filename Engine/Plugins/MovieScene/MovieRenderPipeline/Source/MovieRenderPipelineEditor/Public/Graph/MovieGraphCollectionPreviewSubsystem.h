// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "EditorSubsystem.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxDefs.h"
#include "Graph/MovieGraphRenderLayerSubsystem.h"
#include "Internationalization/Text.h"
#include "PrimitiveComponentId.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"
#include "TickableEditorObject.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "MovieGraphCollectionPreviewSubsystem.generated.h"

#define UE_API MOVIERENDERPIPELINEEDITOR_API

class AActor;
class FMovieGraphCollectionPreviewViewExtension;
class ISceneViewExtension;
class SNotificationItem;
class ULevel;
class UMovieGraphCollection;
class UToolMenu;
class UWorld;
struct FPropertyChangedEvent;
struct FFolder;

namespace UE::MovieGraph::CollectionPreview::Tests
{
	struct FSubsystemTestAccessor;
}

/** A single collection match returned for editor inspection. */
USTRUCT(meta=(PythonType))
struct FMovieGraphEditorCollectionMatch
{
	GENERATED_BODY()

	/** The display name of the match. */
	UPROPERTY(meta=(PythonReadOnly))
	FString Name;

	/** The object associated with the match, or nullptr if the match has no corresponding UObject. */
	UPROPERTY(meta=(PythonReadOnly))
	TObjectPtr<UObject> Object = nullptr;
};

/** How a previewed collection is shown in the level editor viewports. */
UENUM(BlueprintType)
enum class EMovieGraphCollectionPreviewMode : uint8
{
	/** Only primitives matched by the collection are drawn. */
	Isolate,

	/** Primitives matched by the collection are not drawn; everything else is. */
	Hide
};

/**
 * Previews a collection in the level editor viewports without modifying any actor or component state. The preview is transient: it is never
 * saved, never transacted, and is cleared when the map changes or the owning graph editor closes. Only one collection can be previewed at a time.
 *
 * The preview includes only loaded matches and affects only primitives. Lights, fog and other non-primitive components keep affecting the
 * viewport. Depending on the renderer features in use, hidden primitives may still contribute to shadows, reflections, or GI. Renders (Movie
 * Render Queue, Quick Render) are never affected. Changes to the collection or world mark the preview out of date; use Refresh Preview to
 * update the snapshot shown in the viewports.
 */
UCLASS(MinimalAPI)
class UMovieGraphCollectionPreviewSubsystem final : public UEditorSubsystem, public FTickableEditorObject
{
	GENERATED_BODY()

public:
	/**
	 * Starts previewing the collection in the level editor viewports, replacing any existing preview. The collection is evaluated against the
	 * editor world once. Later edits mark the preview out of date until RefreshPreview() is called.
	 *
	 * Python scripting: if the collection is null, raises an error and no preview starts; otherwise, replaces any active preview.
	 */
	UFUNCTION(BlueprintCallable, Category = "Movie Graph|Collection Preview")
	UE_API void StartPreview(UMovieGraphCollection* InCollection, const EMovieGraphCollectionPreviewMode InMode);

	/** Updates the active preview's snapshot after collection or world edits. Does nothing if inactive; clears an invalid preview. */
	UFUNCTION(BlueprintCallable, Category = "Movie Graph|Collection Preview")
	UE_API void RefreshPreview();

	/** Whether relevant edits have occurred since the active preview's last evaluation. False if no preview is active. */
	UFUNCTION(BlueprintPure, Category = "Movie Graph|Collection Preview")
	UE_API bool IsPreviewOutOfDate() const;

	/** Stops the active preview (if any) and redraws the level editor viewports. */
	UFUNCTION(BlueprintCallable, Category = "Movie Graph|Collection Preview")
	UE_API void StopPreview();

	/** Gets the collection being previewed, or nullptr if no preview is active. */
	UFUNCTION(BlueprintCallable, Category = "Movie Graph|Collection Preview")
	UE_API UMovieGraphCollection* GetPreviewedCollection() const;

	/** Gets the mode of the active preview. Only meaningful if GetPreviewedCollection() is not null. */
	UFUNCTION(BlueprintCallable, Category = "Movie Graph|Collection Preview")
	UE_API EMovieGraphCollectionPreviewMode GetPreviewMode() const;

	/**
	 * Returns the actors and components matched by a fresh evaluation of the active preview. Use GetCollectionMatches() to include
	 * matches from all sources. Returns an empty result when the preview is inactive.
	 */
	UFUNCTION(BlueprintCallable, Category = "Movie Graph|Collection Preview")
	UE_API FMovieGraphEvaluationResult GetPreviewEvaluationResult() const;

	/** Returns collection matches from all sources in the given world. Defaults to the editor world. */
	UFUNCTION(meta=(PythonCallable), Category = "Movie Graph|Collection Preview")
	UE_API TArray<FMovieGraphEditorCollectionMatch> GetCollectionMatches(const UMovieGraphCollection* InCollection, const UWorld* InWorld = nullptr) const;

	/** Determines if the given collection is being previewed with the given mode. */
	UE_API bool IsPreviewing(const UMovieGraphCollection* InCollection, const EMovieGraphCollectionPreviewMode InMode) const;

	//~ Begin UEditorSubsystem interface
	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void Deinitialize() override;
	//~ End UEditorSubsystem interface

	//~ Begin FTickableEditorObject interface
	UE_API virtual void Tick(float DeltaTime) override;
	UE_API virtual bool IsTickable() const override;
	UE_API virtual ETickableTickType GetTickableTickType() const override;
	UE_API virtual TStatId GetStatId() const override;
	//~ End FTickableEditorObject interface

private:
	friend class FMovieGraphCollectionPreviewViewExtension;

	/** Allows automation tests to inspect preview state without exposing implementation details to callers. */
	friend struct UE::MovieGraph::CollectionPreview::Tests::FSubsystemTestAccessor;

	/** Gets the ids of the primitives that the preview applies to, derived from the latest evaluation. Game thread only. */
	const TSet<FPrimitiveComponentId>& GetPreviewPrimitiveIds() const;

	/** Gets the number of actors and components matched by the latest evaluation. */
	void GetLastEvaluationCounts(int32& OutNumActors, int32& OutNumComponents) const;

	/** Gets the world that the preview was last evaluated against. */
	UWorld* GetPreviewWorld() const;

	/** Gets the scene view extension which applies the preview to level editor viewports. */
	TSharedPtr<ISceneViewExtension, ESPMode::ThreadSafe> GetViewExtension() const;

	/** Marks the snapshot out of date without evaluating the collection or redrawing viewports. */
	void MarkPreviewOutOfDate();

	/** Calls the map change and world cleanup handlers directly, since broadcasting those delegates has editor-wide side effects. */
	friend class FMovieGraphCollectionPreviewLifetimeTest;

	void RegisterContextMenu();
	void BuildContextMenu(UToolMenu* InMenu);

	/** Evaluates the previewed collection and rebuilds the primitive id set. */
	void Reevaluate();

	/** Redraws level viewports, resetting path tracing accumulation only in the preview's world. */
	void RedrawViewports(UWorld* InWorld) const;

	/** Determines if the previewed collection was destroyed, or removed from its graph. */
	bool IsPreviewedCollectionStale() const;

	/** Shows the preview notification, or updates its text if it is already visible. */
	void UpdateNotification();

	/** Dismisses the preview notification if it is visible. */
	void DismissNotification();

	void HandleObjectModified(UObject* InObject);
	void HandleObjectPropertyChanged(UObject* InObject, FPropertyChangedEvent& InPropertyChangedEvent);
	void HandleLevelActorChanged(AActor* InActor);
	void HandleLevelChanged(ULevel* InLevel, UWorld* InWorld);
	void HandleFolderMoved(UWorld& InWorld, const FFolder& InOldFolder, const FFolder& InNewFolder);
	void HandleFolderDeleted(UWorld& InWorld, const FFolder& InFolder);
	void HandlePostUndoRedo(TConstArrayView<UObject*> Objects);
	void HandleMapChange(uint32 InMapChangeFlags);
	void HandleWorldCleanup(UWorld* InWorld, bool bInSessionEnded, bool bInCleanupResources);

	/** Determines if a change to the given object could change the result of the previewed collection. */
	bool IsRelevantObject(const UObject* InObject) const;

private:
	/** The collection being previewed. Weak so that the preview never keeps a deleted node alive. */
	TWeakObjectPtr<UMovieGraphCollection> PreviewedCollection;

	/** The mode of the active preview. */
	EMovieGraphCollectionPreviewMode PreviewMode = EMovieGraphCollectionPreviewMode::Isolate;

	/** The world that the preview was last evaluated against. */
	TWeakObjectPtr<UWorld> PreviewWorld;

	/** Ids of the primitives matched by the latest evaluation. Ids (rather than actors) are kept so stale actors are never referenced. */
	TSet<FPrimitiveComponentId> PreviewPrimitiveIds;

	/** Number of actors matched by the latest evaluation. */
	int32 NumMatchedActors = 0;

	/** Number of components matched by the latest evaluation. */
	int32 NumMatchedComponents = 0;

	/** Number of matches in the latest evaluation that are neither actors nor actor components, including matches without a UObject. */
	int32 NumOtherMatches = 0;

	/** Number of matches with nothing drawable for the preview to affect. */
	int32 NumUnaffectedMatches = 0;

	/** Whether relevant edits have occurred since the snapshot was evaluated. */
	bool bPreviewOutOfDate = false;

	/** Applies the preview to level editor viewports. */
	TSharedPtr<FMovieGraphCollectionPreviewViewExtension, ESPMode::ThreadSafe> ViewExtension;

	/** The notification shown while a preview is active. */
	TWeakPtr<SNotificationItem> PreviewNotification;
};

namespace UE::MovieGraph::CollectionPreview
{
	/** A menu entry for a collection preview action, which can be added to either a menu builder or a tool menu. */
	struct FMenuEntry
	{
		FName Name;
		FText Label;
		FText ToolTip;
		FSlateIcon Icon;
		FUIAction Action;
		EUserInterfaceActionType ActionType = EUserInterfaceActionType::Button;
	};

	/** Gets the preview menu entries for a collection (Select in Outliner, Isolate/Hide in Viewport, and Refresh/Stop Preview, enabled while a preview is active). */
	UE_API TArray<FMenuEntry> GetMenuEntries(UMovieGraphCollection* InCollection);

	/**
	 * Selects collection matches in the Outliner. Components select their owning actors, and other sources provide selection elements. The selection change is a single undoable transaction.
	 */
	UE_API void SelectInOutliner(const UMovieGraphCollection* InCollection);

	/** Starts a preview of the collection with the given mode, or stops it if the collection is already being previewed with that mode. */
	UE_API void TogglePreview(UMovieGraphCollection* InCollection, const EMovieGraphCollectionPreviewMode InMode);
}

#undef UE_API
