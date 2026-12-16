// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Graph/MovieGraphCollectionPreviewSubsystem.h"
#include "ShowFlags/LightingShowFlags.h"

#include "Components/ActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "EdGraph/EdGraphNode.h"
#include "Editor.h"
#include "EditorActorFolders.h"
#include "Editor/EditorEngine.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "GameFramework/Actor.h"
#include "Graph/MovieEdGraphNode.h"
#include "Graph/MovieGraphConfig.h"
#include "Graph/MovieGraphCollectionEvaluationContext.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Graph/MovieGraphNode.h"
#include "Graph/Nodes/MovieGraphCollectionNode.h"
#include "Kismet/KismetSystemLibrary.h"
#include "LevelEditorViewport.h"
#include "MovieRenderPipelineCoreModule.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "SceneViewExtensionContext.h"
#include "ScopedTransaction.h"
#include "Selection.h"
#include "Styling/AppStyle.h"
#include "ToolMenu.h"
#include "ToolMenuSection.h"
#include "ToolMenus.h"
#include "UObject/Stack.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Notifications/SNotificationList.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MovieGraphCollectionPreviewSubsystem)

#define LOCTEXT_NAMESPACE "MovieGraphCollectionPreview"

namespace UE::MovieGraph::CollectionPreview::Private
{
	void ReportScriptError(const FString& InErrorMessage)
	{
		if (FFrame::GetThreadLocalTopStackFrame())
		{
			UKismetSystemLibrary::RaiseScriptError(InErrorMessage);
			return;
		}

		// RaiseScriptError cannot report errors from native callers.
		UE_LOGF(LogMovieRenderPipeline, Error, "%ls", *InErrorMessage);
	}

	UWorld* GetEditorWorld()
	{
		return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	}

	UMovieGraphCollectionPreviewSubsystem* GetSubsystem()
	{
		return GEditor ? GEditor->GetEditorSubsystem<UMovieGraphCollectionPreviewSubsystem>() : nullptr;
	}

	void VisitEditorMatches(const UMovieGraphCollection* Collection, const UWorld* World, FMovieGraphCollectionEditorMatchVisitor Visitor)
	{
		if (Collection && World)
		{
			FMovieGraphCollectionEvaluationContext EvaluationContext(World);
			Collection->EvaluateMatches(EvaluationContext);
			EvaluationContext.VisitEditorMatches(Visitor);
		}
	}

	FText GetModeDisplayText(const EMovieGraphCollectionPreviewMode InMode)
	{
		return (InMode == EMovieGraphCollectionPreviewMode::Isolate)
			? LOCTEXT("PreviewMode_Isolate", "Isolate")
			: LOCTEXT("PreviewMode_Hide", "Hide");
	}
}

/**
 * Applies the collection preview to the views of level editor viewports. Renders (Movie Render Queue, Quick Render, thumbnails) gather
 * extensions without a viewport, and other editors' viewports aren't level viewports, so they are never affected.
 */
class FMovieGraphCollectionPreviewViewExtension final : public FSceneViewExtensionBase
{
public:
	FMovieGraphCollectionPreviewViewExtension(const FAutoRegister& InAutoRegister, UMovieGraphCollectionPreviewSubsystem* InSubsystem)
		: FSceneViewExtensionBase(InAutoRegister)
		, WeakSubsystem(InSubsystem)
	{
	}

	//~ Begin ISceneViewExtension interface
	virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override
	{
	}

	virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override
	{
		const UMovieGraphCollectionPreviewSubsystem* Subsystem = WeakSubsystem.Get();
		if (!Subsystem || !Subsystem->GetPreviewedCollection())
		{
			return;
		}

		// Level viewports can show a PIE or Simulate world; primitive ids are only meaningful for the world the preview was evaluated against
		const UWorld* PreviewWorld = Subsystem->GetPreviewWorld();
		if (!PreviewWorld || !InViewFamily.Scene || (InViewFamily.Scene != PreviewWorld->Scene))
		{
			return;
		}

		const TSet<FPrimitiveComponentId>& PreviewPrimitiveIds = Subsystem->GetPreviewPrimitiveIds();
		if (Subsystem->GetPreviewMode() == EMovieGraphCollectionPreviewMode::Isolate)
		{
			// Respect any isolation that's already active; the result may be empty, which is the correct "nothing in common" answer
			if (InView.ShowOnlyPrimitives.IsSet())
			{
				InView.ShowOnlyPrimitives = InView.ShowOnlyPrimitives->Intersect(PreviewPrimitiveIds);
			}
			else
			{
				InView.ShowOnlyPrimitives = PreviewPrimitiveIds;
			}
		}
		else
		{
			InView.HiddenPrimitives.Append(PreviewPrimitiveIds);
		}
	}

	virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override
	{
	}
	//~ End ISceneViewExtension interface

protected:
	//~ Begin FSceneViewExtensionBase interface
	virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& InContext) const override
	{
		// The subsystem's state is game-thread only
		if (!IsInGameThread() || !InContext.Viewport || !GEditor)
		{
			return false;
		}

		const UMovieGraphCollectionPreviewSubsystem* Subsystem = WeakSubsystem.Get();
		if (!Subsystem || !Subsystem->GetPreviewedCollection())
		{
			return false;
		}

		for (const FLevelEditorViewportClient* LevelViewportClient : GEditor->GetLevelViewportClients())
		{
			if (LevelViewportClient && (LevelViewportClient->Viewport == InContext.Viewport))
			{
				return true;
			}
		}

		return false;
	}
	//~ End FSceneViewExtensionBase interface

private:
	TWeakObjectPtr<UMovieGraphCollectionPreviewSubsystem> WeakSubsystem;
};

void UMovieGraphCollectionPreviewSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	ViewExtension = FSceneViewExtensions::NewExtension<FMovieGraphCollectionPreviewViewExtension>(this);
	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateUObject(this, &UMovieGraphCollectionPreviewSubsystem::RegisterContextMenu));

	FCoreUObjectDelegates::OnObjectModified.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleObjectModified);
	FCoreUObjectDelegates::OnObjectPropertyChanged.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleObjectPropertyChanged);
	FEditorDelegates::PostUndoRedo.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandlePostUndoRedo);
	FEditorDelegates::MapChange.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleMapChange);
	FActorFolders::OnFolderMoved.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleFolderMoved);
	FActorFolders::OnFolderDeleted.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleFolderDeleted);
	FWorldDelegates::LevelAddedToWorld.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleLevelChanged);
	FWorldDelegates::LevelRemovedFromWorld.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleLevelChanged);
	FWorldDelegates::OnWorldCleanup.AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleWorldCleanup);

	if (GEngine)
	{
		GEngine->OnLevelActorAdded().AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleLevelActorChanged);
		GEngine->OnLevelActorDeleted().AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleLevelActorChanged);
		GEngine->OnActorMoved().AddUObject(this, &UMovieGraphCollectionPreviewSubsystem::HandleLevelActorChanged);
	}
}

void UMovieGraphCollectionPreviewSubsystem::Deinitialize()
{
	StopPreview();
	UToolMenus::UnRegisterStartupCallback(this);
	UToolMenus::UnregisterOwner(this);

	FCoreUObjectDelegates::OnObjectModified.RemoveAll(this);
	FCoreUObjectDelegates::OnObjectPropertyChanged.RemoveAll(this);
	FEditorDelegates::PostUndoRedo.RemoveAll(this);
	FEditorDelegates::MapChange.RemoveAll(this);
	FActorFolders::OnFolderMoved.RemoveAll(this);
	FActorFolders::OnFolderDeleted.RemoveAll(this);
	FWorldDelegates::LevelAddedToWorld.RemoveAll(this);
	FWorldDelegates::LevelRemovedFromWorld.RemoveAll(this);
	FWorldDelegates::OnWorldCleanup.RemoveAll(this);

	if (GEngine)
	{
		GEngine->OnLevelActorAdded().RemoveAll(this);
		GEngine->OnLevelActorDeleted().RemoveAll(this);
		GEngine->OnActorMoved().RemoveAll(this);
	}

	// FSceneViewExtensions only holds weak references, so this unregisters the extension
	ViewExtension.Reset();

	Super::Deinitialize();
}

void UMovieGraphCollectionPreviewSubsystem::RegisterContextMenu()
{
	FToolMenuOwnerScoped OwnerScoped(this);
	UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("GraphEditor.GraphNodeContextMenu.MoviePipelineEdGraphNode");
	Menu->AddDynamicSection("MovieGraphCollectionPreview", FNewToolMenuDelegate::CreateUObject(this, &UMovieGraphCollectionPreviewSubsystem::BuildContextMenu));
}

void UMovieGraphCollectionPreviewSubsystem::BuildContextMenu(UToolMenu* InMenu)
{
	const UGraphNodeContextMenuContext* Context = InMenu->FindContext<UGraphNodeContextMenuContext>();
	const UMoviePipelineEdGraphNode* GraphNode = Context ? Cast<UMoviePipelineEdGraphNode>(Context->Node) : nullptr;
	const UMovieGraphCollectionNode* CollectionNode = GraphNode ? Cast<UMovieGraphCollectionNode>(GraphNode->GetRuntimeNode()) : nullptr;
	if (!CollectionNode)
	{
		return;
	}

	FToolMenuSection& Section = InMenu->AddSection("MovieGraphCollectionPreview", LOCTEXT("CollectionPreviewSection", "Collection Preview"));
	for (const UE::MovieGraph::CollectionPreview::FMenuEntry& MenuEntry : UE::MovieGraph::CollectionPreview::GetMenuEntries(CollectionNode->Collection))
	{
		Section.AddMenuEntry(MenuEntry.Name, MenuEntry.Label, MenuEntry.ToolTip, MenuEntry.Icon, FToolUIActionChoice(MenuEntry.Action), MenuEntry.ActionType);
	}
}

void UMovieGraphCollectionPreviewSubsystem::StartPreview(UMovieGraphCollection* InCollection, const EMovieGraphCollectionPreviewMode InMode)
{
	using namespace UE::MovieGraph::CollectionPreview::Private;

	if (!InCollection)
	{
		ReportScriptError(TEXT("StartPreview: Collection is null."));
		return;
	}

	if (!GetEditorWorld())
	{
		ReportScriptError(TEXT("StartPreview: There is no editor world to preview the collection in."));
		return;
	}

	PreviewedCollection = InCollection;
	PreviewMode = InMode;

	Reevaluate();
	UpdateNotification();
}

void UMovieGraphCollectionPreviewSubsystem::RefreshPreview()
{
	if (PreviewedCollection.IsExplicitlyNull())
	{
		return;
	}

	if (IsPreviewedCollectionStale())
	{
		StopPreview();
		return;
	}

	Reevaluate();
	UpdateNotification();
}

void UMovieGraphCollectionPreviewSubsystem::StopPreview()
{
	const bool bWasPreviewing = !PreviewedCollection.IsExplicitlyNull();
	UWorld* World = PreviewWorld.Get();

	PreviewedCollection.Reset();
	PreviewWorld.Reset();
	PreviewPrimitiveIds.Empty();
	NumMatchedActors = 0;
	NumMatchedComponents = 0;
	NumOtherMatches = 0;
	NumUnaffectedMatches = 0;
	bPreviewOutOfDate = false;

	DismissNotification();

	if (bWasPreviewing)
	{
		RedrawViewports(World);
	}
}

UMovieGraphCollection* UMovieGraphCollectionPreviewSubsystem::GetPreviewedCollection() const
{
	return PreviewedCollection.Get();
}

EMovieGraphCollectionPreviewMode UMovieGraphCollectionPreviewSubsystem::GetPreviewMode() const
{
	return PreviewMode;
}

FMovieGraphEvaluationResult UMovieGraphCollectionPreviewSubsystem::GetPreviewEvaluationResult() const
{
	using namespace UE::MovieGraph::CollectionPreview::Private;
	FMovieGraphEvaluationResult Result;
	VisitEditorMatches(PreviewedCollection.Get(), GetEditorWorld(), [&Result](const FMovieGraphCollectionEditorMatchView& Match)
	{
		if (AActor* Actor = Cast<AActor>(Match.Object))
		{
			Result.MatchingActors.Add(Actor);
		}
		else if (UActorComponent* Component = Cast<UActorComponent>(Match.Object))
		{
			Result.MatchingComponents.Add(Component);
		}
	});
	return Result;
}

TArray<FMovieGraphEditorCollectionMatch> UMovieGraphCollectionPreviewSubsystem::GetCollectionMatches(const UMovieGraphCollection* InCollection, const UWorld* InWorld) const
{
	using namespace UE::MovieGraph::CollectionPreview::Private;
	TArray<FMovieGraphEditorCollectionMatch> Result;
	VisitEditorMatches(InCollection, InWorld ? InWorld : GetEditorWorld(), [&Result](const FMovieGraphCollectionEditorMatchView& Match)
	{
		FMovieGraphEditorCollectionMatch& Entry = Result.AddDefaulted_GetRef();
		Entry.Name = Match.Name;
		Entry.Object = Match.Object;
	});
	return Result;
}

bool UMovieGraphCollectionPreviewSubsystem::IsPreviewing(const UMovieGraphCollection* InCollection, const EMovieGraphCollectionPreviewMode InMode) const
{
	return InCollection && (PreviewedCollection.Get() == InCollection) && (PreviewMode == InMode);
}

const TSet<FPrimitiveComponentId>& UMovieGraphCollectionPreviewSubsystem::GetPreviewPrimitiveIds() const
{
	return PreviewPrimitiveIds;
}

void UMovieGraphCollectionPreviewSubsystem::GetLastEvaluationCounts(int32& OutNumActors, int32& OutNumComponents) const
{
	OutNumActors = NumMatchedActors;
	OutNumComponents = NumMatchedComponents;
}

UWorld* UMovieGraphCollectionPreviewSubsystem::GetPreviewWorld() const
{
	return PreviewWorld.Get();
}

TSharedPtr<ISceneViewExtension, ESPMode::ThreadSafe> UMovieGraphCollectionPreviewSubsystem::GetViewExtension() const
{
	return ViewExtension;
}

void UMovieGraphCollectionPreviewSubsystem::MarkPreviewOutOfDate()
{
	if (!PreviewedCollection.IsExplicitlyNull() && !bPreviewOutOfDate)
	{
		bPreviewOutOfDate = true;
		UpdateNotification();
	}
}

bool UMovieGraphCollectionPreviewSubsystem::IsPreviewOutOfDate() const
{
	return bPreviewOutOfDate;
}

void UMovieGraphCollectionPreviewSubsystem::Tick(float DeltaTime)
{
	if (PreviewedCollection.IsExplicitlyNull())
	{
		return;
	}

	if (IsPreviewedCollectionStale())
	{
		StopPreview();
	}
}

bool UMovieGraphCollectionPreviewSubsystem::IsTickable() const
{
	return !PreviewedCollection.IsExplicitlyNull();
}

ETickableTickType UMovieGraphCollectionPreviewSubsystem::GetTickableTickType() const
{
	return HasAnyFlags(RF_ClassDefaultObject) ? ETickableTickType::Never : ETickableTickType::Conditional;
}

TStatId UMovieGraphCollectionPreviewSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UMovieGraphCollectionPreviewSubsystem, STATGROUP_Tickables);
}

void UMovieGraphCollectionPreviewSubsystem::Reevaluate()
{
	bPreviewOutOfDate = false;

	PreviewPrimitiveIds.Reset();
	NumMatchedActors = 0;
	NumMatchedComponents = 0;
	NumOtherMatches = 0;
	NumUnaffectedMatches = 0;

	UWorld* World = UE::MovieGraph::CollectionPreview::Private::GetEditorWorld();
	PreviewWorld = World;

	UE::MovieGraph::CollectionPreview::Private::VisitEditorMatches(PreviewedCollection.Get(), World, [this](const FMovieGraphCollectionEditorMatchView& Match)
	{
		if (Match.Object && Match.Object->IsA<AActor>())
		{
			++NumMatchedActors;
		}
		else if (Match.Object && Match.Object->IsA<UActorComponent>())
		{
			++NumMatchedComponents;
		}
		else
		{
			++NumOtherMatches;
		}
		for (FPrimitiveComponentId Id : Match.PrimitiveIds)
		{
			PreviewPrimitiveIds.Add(Id);
		}
		if (Match.PrimitiveIds.IsEmpty())
		{
			++NumUnaffectedMatches;
		}
	});

	RedrawViewports(World);
}

void UMovieGraphCollectionPreviewSubsystem::RedrawViewports(UWorld* InWorld) const
{
	if (!GEditor)
	{
		return;
	}

	for (FLevelEditorViewportClient* ViewportClient : GEditor->GetLevelViewportClients())
	{
		if (ViewportClient && InWorld && (ViewportClient->GetWorld() == InWorld) && ViewportClient->EngineShowFlags.As<FLightingShowFlags>().PathTracing)
		{
			// Visibility filters do not modify the scene, so they cannot invalidate path tracing accumulation by themselves.
			ViewportClient->SetIsCameraCut();
		}
	}

	GEditor->RedrawLevelEditingViewports();
}

bool UMovieGraphCollectionPreviewSubsystem::IsPreviewedCollectionStale() const
{
	const UMovieGraphCollection* Collection = PreviewedCollection.Get();
	if (!IsValid(Collection))
	{
		return true;
	}

	const UWorld* World = PreviewWorld.Get();
	if (!World || (World != UE::MovieGraph::CollectionPreview::Private::GetEditorWorld()))
	{
		return true;
	}

	// Deleting a node only removes it from its graph (so it can be restored by undo); it isn't destroyed right away
	if (const UMovieGraphNode* OwningNode = Collection->GetTypedOuter<UMovieGraphNode>())
	{
		const UMovieGraphConfig* OwningGraph = OwningNode->GetTypedOuter<UMovieGraphConfig>();
		if (!IsValid(OwningNode) || (OwningGraph && !OwningGraph->GetNodes().Contains(OwningNode)))
		{
			return true;
		}
	}

	return false;
}

void UMovieGraphCollectionPreviewSubsystem::UpdateNotification()
{
	const UMovieGraphCollection* Collection = PreviewedCollection.Get();
	if (!Collection || !FSlateApplication::IsInitialized())
	{
		return;
	}

	const FString& CollectionName = Collection->GetCollectionName();
	FText Text = FText::Format(
		LOCTEXT("PreviewNotification_Text", "Previewing collection '{0}' ({1})"),
		FText::FromString(CollectionName.IsEmpty() ? Collection->GetName() : CollectionName),
		UE::MovieGraph::CollectionPreview::Private::GetModeDisplayText(PreviewMode));

	if (bPreviewOutOfDate)
	{
		Text = FText::Format(LOCTEXT("PreviewNotification_OutOfDate", "{0} - Out of date"), Text);
	}

	FText SubText = FText::Format(
		LOCTEXT("PreviewNotification_SubText", "Found {0} {0}|plural(one=actor,other=actors), {1} {1}|plural(one=component,other=components) and {2} other {2}|plural(one=match,other=matches)."),
		NumMatchedActors, NumMatchedComponents, NumOtherMatches);
	if (NumUnaffectedMatches > 0)
	{
		SubText = FText::Format(
			LOCTEXT("PreviewNotification_SubTextUnaffected", "{0}\n{1} {1}|plural(one=match has,other=matches have) nothing drawable (for example a light or fog) and {1}|plural(one=is,other=are) not affected."),
			SubText, NumUnaffectedMatches);
	}

	SubText = FText::Format(
		LOCTEXT("PreviewNotification_ManualRefresh", "{0}\nSnapshot preview. Use Refresh Preview to apply collection or world changes."),
		SubText);

	if (const TSharedPtr<SNotificationItem> Notification = PreviewNotification.Pin())
	{
		Notification->SetText(Text);
		Notification->SetSubText(SubText);
		return;
	}

	FNotificationInfo Info(Text);
	Info.SubText = SubText;
	Info.bFireAndForget = false;
	Info.bUseLargeFont = false;
	Info.bUseThrobber = false;
	Info.bUseSuccessFailIcons = false;
	Info.WidthOverride = 400.f;
	Info.ButtonDetails.Add(FNotificationButtonInfo(
		LOCTEXT("PreviewNotification_RefreshButton", "Refresh Preview"),
		LOCTEXT("PreviewNotification_RefreshButton_Tooltip", "Re-evaluate the active collection against the loaded editor world and update the viewport snapshot."),
		FSimpleDelegate::CreateWeakLambda(this, [this]()
		{
			RefreshPreview();
		}),
		SNotificationItem::CS_None));
	Info.ButtonDetails.Add(FNotificationButtonInfo(
		LOCTEXT("PreviewNotification_StopButton", "Stop Preview"),
		LOCTEXT("PreviewNotification_StopButton_Tooltip", "Stop previewing the collection, and restore the level editor viewports."),
		FSimpleDelegate::CreateWeakLambda(this, [this]()
		{
			StopPreview();
		}),
		SNotificationItem::CS_None));

	PreviewNotification = FSlateNotificationManager::Get().AddNotification(Info);
}

void UMovieGraphCollectionPreviewSubsystem::DismissNotification()
{
	if (const TSharedPtr<SNotificationItem> Notification = PreviewNotification.Pin())
	{
		if (FSlateApplication::IsInitialized())
		{
			Notification->Fadeout();
		}
	}

	PreviewNotification.Reset();
}

void UMovieGraphCollectionPreviewSubsystem::HandleObjectModified(UObject* InObject)
{
	if (IsRelevantObject(InObject))
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandleObjectPropertyChanged(UObject* InObject, FPropertyChangedEvent& InPropertyChangedEvent)
{
	if (IsRelevantObject(InObject))
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandleLevelActorChanged(AActor* InActor)
{
	if (InActor && !PreviewedCollection.IsExplicitlyNull() && (InActor->GetWorld() == PreviewWorld.Get()))
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandleLevelChanged(ULevel* InLevel, UWorld* InWorld)
{
	// Covers World Partition cells and streaming levels loading/unloading in the editor
	if (InWorld && (InWorld == PreviewWorld.Get()))
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandlePostUndoRedo(TConstArrayView<UObject*> Objects)
{
	MarkPreviewOutOfDate();
}

void UMovieGraphCollectionPreviewSubsystem::HandleFolderMoved(UWorld& InWorld, const FFolder& InOldFolder, const FFolder& InNewFolder)
{
	if (&InWorld == PreviewWorld.Get())
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandleFolderDeleted(UWorld& InWorld, const FFolder& InFolder)
{
	if (&InWorld == PreviewWorld.Get())
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandleMapChange(uint32 InMapChangeFlags)
{
	if (InMapChangeFlags & (MapChangeEventFlags::NewMap | MapChangeEventFlags::WorldTornDown))
	{
		StopPreview();
	}
	else
	{
		MarkPreviewOutOfDate();
	}
}

void UMovieGraphCollectionPreviewSubsystem::HandleWorldCleanup(UWorld* InWorld, bool bInSessionEnded, bool bInCleanupResources)
{
	if (InWorld && (InWorld == PreviewWorld.Get()))
	{
		StopPreview();
	}
}

bool UMovieGraphCollectionPreviewSubsystem::IsRelevantObject(const UObject* InObject) const
{
	if (!InObject || PreviewedCollection.IsExplicitlyNull())
	{
		return false;
	}

	// Condition groups and queries are owned by the collection
	const UMovieGraphCollection* Collection = PreviewedCollection.Get();
	if (Collection && ((InObject == Collection) || InObject->IsIn(Collection)))
	{
		return true;
	}

	// A change to any object in the world can affect whether it matches the collection.
	const UWorld* World = PreviewWorld.Get();
	return World && InObject->GetWorld() == World;
}

namespace UE::MovieGraph::CollectionPreview
{
	TArray<FMenuEntry> GetMenuEntries(UMovieGraphCollection* InCollection)
	{
		TArray<FMenuEntry> MenuEntries;

		const TWeakObjectPtr<UMovieGraphCollection> WeakCollection = InCollection;
		const FCanExecuteAction CanExecuteWithCollection = FCanExecuteAction::CreateLambda([WeakCollection]()
		{
			return WeakCollection.IsValid();
		});

		{
			FMenuEntry& SelectEntry = MenuEntries.AddDefaulted_GetRef();
			SelectEntry.Name = TEXT("SelectInOutliner");
			SelectEntry.Label = LOCTEXT("SelectInOutliner_Label", "Select in Outliner");
			SelectEntry.ToolTip = LOCTEXT("SelectInOutliner_Tooltip", "Select collection matches in the Outliner. Matched actor components select their owners.");
			SelectEntry.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("FoliageEditMode.SelectAll"));
			SelectEntry.Action = FUIAction(
				FExecuteAction::CreateLambda([WeakCollection]()
				{
					SelectInOutliner(WeakCollection.Get());
				}),
				CanExecuteWithCollection);
		}

		auto AddModeEntry = [&MenuEntries, &WeakCollection, &CanExecuteWithCollection](
			const FName InName, const FText& InLabel, const FText& InToolTip, const FName InIconName, const EMovieGraphCollectionPreviewMode InMode)
		{
			FMenuEntry& ModeEntry = MenuEntries.AddDefaulted_GetRef();
			ModeEntry.Name = InName;
			ModeEntry.Label = InLabel;
			ModeEntry.ToolTip = InToolTip;
			ModeEntry.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), InIconName);
			ModeEntry.ActionType = EUserInterfaceActionType::ToggleButton;
			ModeEntry.Action = FUIAction(
				FExecuteAction::CreateLambda([WeakCollection, InMode]()
				{
					TogglePreview(WeakCollection.Get(), InMode);
				}),
				CanExecuteWithCollection,
				FGetActionCheckState::CreateLambda([WeakCollection, InMode]()
				{
					const UMovieGraphCollectionPreviewSubsystem* Subsystem = Private::GetSubsystem();
					return (Subsystem && Subsystem->IsPreviewing(WeakCollection.Get(), InMode)) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				}));
		};

		AddModeEntry(
			TEXT("IsolateInViewport"),
			LOCTEXT("IsolateInViewport_Label", "Isolate in Viewport"),
			LOCTEXT("IsolateInViewport_Tooltip", "Preview the collection in the level editor viewports by drawing only the primitives it matches. The preview is a snapshot; use Refresh Preview after edits. Nothing in the level is modified, and renders are not affected."),
			TEXT("Icons.Visible"),
			EMovieGraphCollectionPreviewMode::Isolate);

		AddModeEntry(
			TEXT("HideInViewport"),
			LOCTEXT("HideInViewport_Label", "Hide in Viewport"),
			LOCTEXT("HideInViewport_Tooltip", "Preview the collection in the level editor viewports by hiding the primitives it matches. The preview is a snapshot; use Refresh Preview after edits. Nothing in the level is modified, and renders are not affected."),
			TEXT("Icons.Hidden"),
			EMovieGraphCollectionPreviewMode::Hide);

		const FCanExecuteAction CanExecuteWithPreview = FCanExecuteAction::CreateLambda([]()
		{
			const UMovieGraphCollectionPreviewSubsystem* Subsystem = Private::GetSubsystem();
			return Subsystem && Subsystem->GetPreviewedCollection();
		});

		{
			FMenuEntry& RefreshEntry = MenuEntries.AddDefaulted_GetRef();
			RefreshEntry.Name = "RefreshPreview";
			RefreshEntry.Label = LOCTEXT("RefreshPreview_Label", "Refresh Preview");
			RefreshEntry.ToolTip = LOCTEXT("RefreshPreview_Tooltip", "Re-evaluate the active collection against the loaded editor world and update the viewport snapshot. Collection and world edits mark the preview out of date until it is refreshed.");
			RefreshEntry.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Refresh");
			RefreshEntry.Action = FUIAction(
				FExecuteAction::CreateLambda([]()
				{
					if (UMovieGraphCollectionPreviewSubsystem* PreviewSubsystem = Private::GetSubsystem())
					{
						PreviewSubsystem->RefreshPreview();
					}
				}),
				CanExecuteWithPreview);
		}

		{
			FMenuEntry& StopEntry = MenuEntries.AddDefaulted_GetRef();
			StopEntry.Name = TEXT("StopPreview");
			StopEntry.Label = LOCTEXT("StopPreview_Label", "Stop Preview");
			StopEntry.ToolTip = LOCTEXT("StopPreview_Tooltip", "Stop the active collection preview and restore the level editor viewports.");
			StopEntry.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.X"));
			StopEntry.Action = FUIAction(
				FExecuteAction::CreateLambda([]()
				{
					if (UMovieGraphCollectionPreviewSubsystem* PreviewSubsystem = Private::GetSubsystem())
					{
						PreviewSubsystem->StopPreview();
					}
				}),
				CanExecuteWithPreview);
		}

		return MenuEntries;
	}

	void SelectInOutliner(const UMovieGraphCollection* InCollection)
	{
		UWorld* World = Private::GetEditorWorld();
		if (!InCollection || !World || !GEditor)
		{
			return;
		}

		TSet<AActor*> ActorsToSelect;
		TArray<FTypedElementHandle> ElementsToSelect;
		Private::VisitEditorMatches(InCollection, World, [&ActorsToSelect, &ElementsToSelect](const FMovieGraphCollectionEditorMatchView& Match)
		{
			if (Match.GetSelectionElement)
			{
				if (FTypedElementHandle Element = Match.GetSelectionElement(Match.Object))
				{
					ElementsToSelect.Add(MoveTemp(Element));
				}
			}
			else if (AActor* Actor = Cast<AActor>(Match.Object))
			{
				ActorsToSelect.Add(Actor);
			}
			else if (const UActorComponent* Component = Cast<UActorComponent>(Match.Object))
			{
				if (AActor* Owner = Component->GetOwner())
				{
					ActorsToSelect.Add(Owner);
				}
			}
		});

		const FScopedTransaction Transaction(LOCTEXT("SelectCollectionMatches", "Select Collection Matches"));

		USelection* SelectedActors = GEditor->GetSelectedActors();
		SelectedActors->Modify();
		SelectedActors->BeginBatchSelectOperation();
		UTypedElementSelectionSet* SelectionSet = SelectedActors->GetElementSelectionSet();
		const FTypedElementSelectionOptions Options = FTypedElementSelectionOptions().SetAllowHidden(true);
		if (SelectionSet)
		{
			SelectionSet->ClearSelection(Options);
		}
		else
		{
			SelectedActors->DeselectAll();
		}

		for (AActor* Actor : ActorsToSelect)
		{
			constexpr bool bShouldSelect = true;
			constexpr bool bNotifyAfterSelect = false;
			constexpr bool bSelectEvenIfHidden = true;
			GEditor->SelectActor(Actor, bShouldSelect, bNotifyAfterSelect, bSelectEvenIfHidden);
		}

		if (SelectionSet && !ElementsToSelect.IsEmpty())
		{
			SelectionSet->SelectElements(ElementsToSelect, Options);
		}
		constexpr bool bNotify = false;
		SelectedActors->EndBatchSelectOperation(bNotify);
		GEditor->NoteSelectionChange();
	}

	void TogglePreview(UMovieGraphCollection* InCollection, const EMovieGraphCollectionPreviewMode InMode)
	{
		UMovieGraphCollectionPreviewSubsystem* Subsystem = Private::GetSubsystem();
		if (!InCollection || !Subsystem)
		{
			return;
		}

		if (Subsystem->IsPreviewing(InCollection, InMode))
		{
			Subsystem->StopPreview();
		}
		else
		{
			Subsystem->StartPreview(InCollection, InMode);
		}
	}
}

#undef LOCTEXT_NAMESPACE
