// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Animation/WidgetAnimation.h"
#include "Animation/WidgetAnimationDelegateBinding.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Blueprint/IUserObjectListEntry.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/UserWidgetPool.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/DynamicEntryBox.h"
#include "Components/ListView.h"
#include "Components/NamedSlot.h"
#include "Components/Image.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Debugging/UMGDebugging.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Engine/Engine.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "Extensions/ListEntryEventExtension.h"
#include "Extensions/UIComponentUserWidgetExtension.h"
#include "HAL/IConsoleManager.h"
#include "Input/HittestGrid.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "K2Node_VariableGet.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet/KismetTextLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/DefinePrivateMemberPtr.h"
#include "Misc/ITransaction.h"
#include "MovieScene.h"
#include "ObjectEditorUtils.h"
#include "Rendering/DrawElements.h"
#include "ScopedTransaction.h"
#include "Slate/SObjectTableRow.h"
#include "Slate/SObjectWidget.h"
#include "Styling/WidgetStyle.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenus.h"
#include "Types/PaintArgs.h"
#include "Types/ReflectionMetadata.h"
#include "UMGLiveEditCommands.h"
#include "UMGLiveEditSettings.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/PropertyAccessUtil.h"
#include "UObject/StrongObjectPtr.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintEditorSubsystem.h"
#include "WidgetBlueprintEditorUtils.h"
#include "WidgetBlueprintLiveEditSubsystem.h"
#include "WidgetBlueprintLiveEditSync.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

// Reads which field notifications a widget broadcasts, which UWidget keeps private.
UE_DEFINE_PRIVATE_MEMBER_PTR(TBitArray<>, GLiveEditTestEnabledFieldNotifications, UWidget, EnabledFieldNotifications);

// Reads the animation event bindings of a user widget, which UUserWidget keeps protected.
UE_DEFINE_PRIVATE_MEMBER_PTR(TArray<FAnimationEventBinding>, GLiveEditTestAnimationCallbacks, UUserWidget, AnimationCallbacks);

// Reads the entry pools of a list view and an entry box, and the Slate widgets a pool caches per widget, which they keep private.
using FLiveEditTestCachedSlateMap = TMap<TObjectKey<UUserWidget>, TSharedPtr<SWidget>>;
UE_DEFINE_PRIVATE_MEMBER_PTR(FUserWidgetPool, GLiveEditTestListEntryPool, UListViewBase, EntryWidgetPool);
UE_DEFINE_PRIVATE_MEMBER_PTR(FUserWidgetPool, GLiveEditTestBoxEntryPool, UDynamicEntryBoxBase, EntryWidgetPool);
UE_DEFINE_PRIVATE_MEMBER_PTR(FLiveEditTestCachedSlateMap, GLiveEditTestCachedSlate, FUserWidgetPool, CachedSlateByWidgetObject);

namespace UE::UMGLiveEdit::Tests::Private
{
	const EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	IConsoleVariable* GetLiveEditVariable()
	{
		return IConsoleManager::Get().FindConsoleVariable(TEXT("UMG.Editor.LiveEditInPIE"));
	}

	/** Turns UMG.Editor.LiveEditInPIE on for one case and restores the previous value afterwards. */
	struct FLiveEditSwitch
	{
		void TurnOn()
		{
			bSavedValue = UE::UMGLiveEdit::bLiveEditInPIE;
			GetLiveEditVariable()->Set(true, ECVF_SetByConsole);
		}

		void Restore() const
		{
			GetLiveEditVariable()->Set(bSavedValue, ECVF_SetByConsole);
		}

		bool bSavedValue = false;
	};

	/** A PIE-typed world registered with the engine, standing in for a PIE session's game world. */
	struct FFakePIEWorld
	{
		void Create()
		{
			World = UWorld::CreateWorld(EWorldType::PIE, false, MakeUniqueObjectName(GetTransientPackage(), UWorld::StaticClass(), TEXT("UMGLiveEditTestWorld")));
			World->SetShouldTick(false);
			GEngine->CreateNewWorldContext(EWorldType::PIE).SetCurrentWorld(World);
		}

		void Destroy()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
				World = nullptr;
			}
		}

		UWorld* World = nullptr;
	};

	/** Counts Construct and Destruct of one user widget through the UMG debugging broadcasts. */
	struct FLifetimeCounter
	{
		explicit FLifetimeCounter(const UUserWidget* InWidget)
			: Widget(InWidget)
		{
			ConstructedHandle = UE::UMG::FDebugging::OnUserWidgetConstructed.AddLambda([this](const UE::UMG::FDebugging::FUserWidgetLifetimeArgs& Args)
			{
				Constructs += Args.UserWidget == Widget ? 1 : 0;
			});
			DestructedHandle = UE::UMG::FDebugging::OnUserWidgetDestructed.AddLambda([this](const UE::UMG::FDebugging::FUserWidgetLifetimeArgs& Args)
			{
				Destructs += Args.UserWidget == Widget ? 1 : 0;
			});
		}

		~FLifetimeCounter()
		{
			UE::UMG::FDebugging::OnUserWidgetConstructed.Remove(ConstructedHandle);
			UE::UMG::FDebugging::OnUserWidgetDestructed.Remove(DestructedHandle);
		}

		const UUserWidget* Widget;
		int32 Constructs = 0;
		int32 Destructs = 0;
		FDelegateHandle ConstructedHandle;
		FDelegateHandle DestructedHandle;
	};

	/** Records UUserWidget::IsLiveRebuildInProgress as each user widget sees it inside its NativeDestruct and NativeConstruct. */
	struct FLiveRebuildProbe
	{
		struct FRecord
		{
			FObjectKey Widget;
			bool bConstruct = false;
			bool bInProgress = false;
		};

		FLiveRebuildProbe()
		{
			using FLifetimeArgs = UE::UMG::FDebugging::FUserWidgetLifetimeArgs;
			ConstructedHandle = UE::UMG::FDebugging::OnUserWidgetConstructed.AddLambda([this](const FLifetimeArgs& Args)
			{
				Records.Add({ FObjectKey(Args.UserWidget), true, UUserWidget::IsLiveRebuildInProgress(Args.UserWidget) });
			});
			DestructedHandle = UE::UMG::FDebugging::OnUserWidgetDestructed.AddLambda([this](const FLifetimeArgs& Args)
			{
				Records.Add({ FObjectKey(Args.UserWidget), false, UUserWidget::IsLiveRebuildInProgress(Args.UserWidget) });
			});
		}

		~FLiveRebuildProbe()
		{
			UE::UMG::FDebugging::OnUserWidgetConstructed.Remove(ConstructedHandle);
			UE::UMG::FDebugging::OnUserWidgetDestructed.Remove(DestructedHandle);
		}

		/** Returns what Widget saw, written as "Destruct true, Construct true". */
		FString Describe(FObjectKey Widget) const
		{
			TArray<FString> Seen;
			for (const FRecord& Record : Records)
			{
				if (Record.Widget == Widget)
				{
					Seen.Add(FString::Printf(TEXT("%s %s"), Record.bConstruct ? TEXT("Construct") : TEXT("Destruct"),
						Record.bInProgress ? TEXT("true") : TEXT("false")));
				}
			}
			return FString::Join(Seen, TEXT(", "));
		}

		/** Returns the records of widgets other than Rebuilt, and how many of them saw a rebuild in progress. */
		TPair<int32, int32> CountOthers(const TArray<FObjectKey>& Rebuilt) const
		{
			TPair<int32, int32> Count(0, 0);
			for (const FRecord& Record : Records)
			{
				if (!Rebuilt.Contains(Record.Widget))
				{
					++Count.Key;
					Count.Value += Record.bInProgress ? 1 : 0;
				}
			}
			return Count;
		}

		TArray<FRecord> Records;
		FDelegateHandle ConstructedHandle;
		FDelegateHandle DestructedHandle;
	};

	/** Creates a widget blueprint; a null root class leaves the tree empty, so a derived blueprint draws its parent's tree. */
	UWidgetBlueprint* CreateBlueprint(const TCHAR* Prefix, TSubclassOf<UUserWidget> ParentClass = UUserWidget::StaticClass(), TSubclassOf<UWidget> RootWidgetClass = UVerticalBox::StaticClass())
	{
		static int32 NextAssetIndex = 0;
		const FString AssetName = FString::Printf(TEXT("WBP_LiveEdit%s_%d"), Prefix, NextAssetIndex++);
		UPackage* Package = CreatePackage(*(FString(TEXT("/Temp/UMGLiveEditTest/")) + AssetName));
		return UWidgetBlueprintEditorSubsystem::CreateWidgetBlueprint(Package, FName(*AssetName), BPTYPE_Normal, ParentClass, RootWidgetClass);
	}

	UWidget* AddNamed(UWidgetBlueprint* Blueprint, TSubclassOf<UWidget> WidgetClass, const TCHAR* Name, UWidget* Parent, int32 ChildIndex = INDEX_NONE)
	{
		UWidget* Widget = Blueprint->WidgetTree->ConstructWidget<UWidget>(WidgetClass, FName(Name));
		FText Error;
		return UWidgetBlueprintEditorSubsystem::AddWidget(Blueprint, Widget, Parent, ChildIndex, Error) ? Widget : nullptr;
	}

	UWidget* FindSource(UWidgetBlueprint* Blueprint, const TCHAR* Name)
	{
		return Blueprint->WidgetTree->FindWidget(FName(Name));
	}

	void Compile(UWidgetBlueprint* Blueprint)
	{
		FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave);
	}

	/** Renders "Name:Class(Child,Child,Slot=Content)" so trees of different objects compare by structure. */
	FString Describe(const UWidget* Widget)
	{
		if (!Widget)
		{
			return TEXT("<null>");
		}

		TArray<FString> Parts;
		if (const UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (int32 ChildIndex = 0; ChildIndex < Panel->GetChildrenCount(); ++ChildIndex)
			{
				Parts.Add(Describe(Panel->GetChildAt(ChildIndex)));
			}
		}

		FString Result = FString::Printf(TEXT("%s:%s"), *Widget->GetName(), *Widget->GetClass()->GetName());
		if (!Parts.IsEmpty())
		{
			Result += TEXT("(") + FString::Join(Parts, TEXT(",")) + TEXT(")");
		}
		return Result;
	}

	bool Rebuild(UUserWidget* Instance, UWidgetBlueprint* Blueprint)
	{
		return Instance->ReinitializeFromWidgetTree(Blueprint->WidgetTree, FWidgetBlueprintEditorUtils::GetNamedSlotContentToMerge(Blueprint));
	}

	UObject* GetVariable(const UUserWidget* Instance, const TCHAR* Name)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Instance->GetClass(), FName(Name));
		return Property ? Property->GetObjectPropertyValue_InContainer(Instance) : nullptr;
	}

	/** Returns the content the outer SObjectWidget currently hosts. */
	TSharedPtr<SWidget> GetHostedContent(const TSharedPtr<SObjectWidget>& Host)
	{
		FChildren* Children = Host ? Host->GetChildren() : nullptr;
		return Children && Children->Num() > 0 ? TSharedPtr<SWidget>(Children->GetChildAt(0)) : TSharedPtr<SWidget>();
	}

	TSharedPtr<SObjectWidget> GetHost(const UUserWidget* Instance)
	{
		const TSharedPtr<SWidget> CachedWidget = Instance->GetCachedWidget();
		return CachedWidget && CachedWidget->GetType() == SObjectWidget::StaticWidgetClass().GetWidgetType()
			? StaticCastSharedPtr<SObjectWidget>(CachedWidget)
			: TSharedPtr<SObjectWidget>();
	}
}

namespace LiveEditTest = UE::UMGLiveEdit::Tests::Private;

// ============================================================================
// Primitives
// ============================================================================

BEGIN_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_Primitives, "UMG.Editor.LiveEdit.Primitives", LiveEditTest::Flags)
	LiveEditTest::FLiveEditSwitch Switch;
	LiveEditTest::FFakePIEWorld PIEWorld;
	UWidgetBlueprint* Blueprint = nullptr;
	UUserWidget* Instance = nullptr;
	TSharedPtr<SObjectWidget> Host;
END_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_Primitives)

void FWidgetBlueprintLiveEditSpec_Primitives::Define()
{
	BeforeEach([this]()
	{
		Switch.TurnOn();
		PIEWorld.Create();

		Blueprint = LiveEditTest::CreateBlueprint(TEXT("Primitives"));
		UWidget* Root = Blueprint->WidgetTree->RootWidget;
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Title"), Root)->bIsVariable = true;
		LiveEditTest::AddNamed(Blueprint, UVerticalBox::StaticClass(), TEXT("Body"), Root);
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Line"), LiveEditTest::FindSource(Blueprint, TEXT("Body")))->bIsVariable = true;
		LiveEditTest::Compile(Blueprint);

		Instance = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		const TSharedRef<SWidget> TakenWidget = Instance->TakeWidget();
		Host = LiveEditTest::GetHost(Instance);
	});

	AfterEach([this]()
	{
		Host.Reset();
		if (Instance)
		{
			Instance->ReleaseSlateResources(true);
			Instance = nullptr;
		}
		Blueprint = nullptr;
		PIEWorld.Destroy();
		Switch.Restore();
	});

	Describe("ReinitializeFromWidgetTree", [this]()
	{
		It("keeps the same object and the same outer SObjectWidget, which hosts the new root", [this]()
		{
			TestTrue(TEXT("fixture has a host"), Host.IsValid());
			const UWidget* OldTitle = Instance->WidgetTree->FindWidget(TEXT("Title"));
			LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);

			TestTrue(TEXT("reports the rebuild"), LiveEditTest::Rebuild(Instance, Blueprint));

			TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Instance) == Host);
			TestTrue(TEXT("host still routes to the same object"), Host->GetWidgetObject() == Instance);
			const UWidget* NewRoot = Instance->GetRootWidget();
			TestTrue(TEXT("host shows the new root"), NewRoot && LiveEditTest::GetHostedContent(Host) == NewRoot->GetCachedWidget());
			TestNotEqual(TEXT("widgets are new objects"), static_cast<const UWidget*>(Instance->WidgetTree->FindWidget(TEXT("Title"))), OldTitle);
			TestNotNull(TEXT("added widget is live"), Instance->WidgetTree->FindWidget(TEXT("Added")));
		});

		It("matches the source tree after add, remove, reparent and reorder", [this]()
		{
			UWidget* Root = Blueprint->WidgetTree->RootWidget;
			UPanelWidget* Body = Cast<UPanelWidget>(LiveEditTest::FindSource(Blueprint, TEXT("Body")));
			FText Error;
			LiveEditTest::AddNamed(Blueprint, UImage::StaticClass(), TEXT("Icon"), Body, 0);
			TestTrue(TEXT("reparent Title into Body"), UWidgetBlueprintEditorSubsystem::MoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Title")), Body, INDEX_NONE, Error));
			TestTrue(TEXT("reorder Line to the end"), UWidgetBlueprintEditorSubsystem::MoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Line")), Body, INDEX_NONE, Error));
			LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Footer"), Root);
			TestTrue(TEXT("remove Footer"), UWidgetBlueprintEditorSubsystem::RemoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Footer")), Error));
			const FString Expected = LiveEditTest::Describe(Root);
			TestNotEqual(TEXT("live tree differs before the rebuild"), LiveEditTest::Describe(Instance->GetRootWidget()), Expected);

			LiveEditTest::Rebuild(Instance, Blueprint);

			TestEqual(TEXT("live tree"), LiveEditTest::Describe(Instance->GetRootWidget()), Expected);
		});

		It("points variables at the new widgets and nulls deleted or retyped ones", [this]()
		{
			FText Error;
			TestTrue(TEXT("remove Line"), UWidgetBlueprintEditorSubsystem::RemoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Line")), Error));
			UObject* OldTitle = LiveEditTest::GetVariable(Instance, TEXT("Title"));
			TestNotNull(TEXT("fixture binds Title"), OldTitle);

			LiveEditTest::Rebuild(Instance, Blueprint);

			UObject* NewTitle = LiveEditTest::GetVariable(Instance, TEXT("Title"));
			TestTrue(TEXT("Title points at the new widget"), NewTitle && NewTitle != OldTitle && NewTitle == Instance->WidgetTree->FindWidget(TEXT("Title")));
			TestNull(TEXT("deleted Line is null"), LiveEditTest::GetVariable(Instance, TEXT("Line")));

			TestTrue(TEXT("remove Title"), UWidgetBlueprintEditorSubsystem::RemoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Title")), Error));
			LiveEditTest::AddNamed(Blueprint, UImage::StaticClass(), TEXT("Title"), Blueprint->WidgetTree->RootWidget);

			LiveEditTest::Rebuild(Instance, Blueprint);

			TestTrue(TEXT("retyped widget is live"), Cast<UImage>(Instance->WidgetTree->FindWidget(TEXT("Title"))) != nullptr);
			TestNull(TEXT("a same-named widget of another class leaves the variable null"), LiveEditTest::GetVariable(Instance, TEXT("Title")));
		});

		It("pairs Construct and Destruct", [this]()
		{
			LiveEditTest::FLifetimeCounter Counter(Instance);
			LiveEditTest::Rebuild(Instance, Blueprint);
			TestEqual(TEXT("constructs after one rebuild"), Counter.Constructs, 1);
			TestEqual(TEXT("destructs after one rebuild"), Counter.Destructs, 1);

			Host.Reset();
			Instance->ReleaseSlateResources(true);
			TestEqual(TEXT("constructs after release"), Counter.Constructs, 1);
			TestEqual(TEXT("destructs after release"), Counter.Destructs, 2);
		});

		It("rebuilds an instance without Slate lazily", [this]()
		{
			UUserWidget* Unbuilt = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
			LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Late"), Blueprint->WidgetTree->RootWidget);
			LiveEditTest::FLifetimeCounter Counter(Unbuilt);

			LiveEditTest::Rebuild(Unbuilt, Blueprint);

			TestFalse(TEXT("no Slate after the rebuild"), Unbuilt->GetCachedWidget().IsValid());
			TestEqual(TEXT("no Construct without Slate"), Counter.Constructs, 0);
			TestEqual(TEXT("no Destruct without Slate"), Counter.Destructs, 0);
			TestEqual(TEXT("tree matches the source"), LiveEditTest::Describe(Unbuilt->GetRootWidget()), LiveEditTest::Describe(Blueprint->WidgetTree->RootWidget));

			TSharedPtr<SWidget> UnbuiltHost = Unbuilt->TakeWidget();
			TestEqual(TEXT("Construct once Slate is taken"), Counter.Constructs, 1);
			UnbuiltHost.Reset();
		});

		It("keeps named slot content a parent supplies", [this]()
		{
			UWidgetBlueprint* Inner = LiveEditTest::CreateBlueprint(TEXT("Inner"));
			LiveEditTest::AddNamed(Inner, UNamedSlot::StaticClass(), TEXT("Content"), Inner->WidgetTree->RootWidget);
			LiveEditTest::Compile(Inner);

			UWidgetBlueprint* Outer = LiveEditTest::CreateBlueprint(TEXT("Outer"));
			UWidget* InnerTemplate = LiveEditTest::AddNamed(Outer, Inner->GeneratedClass.Get(), TEXT("InnerWidget"), Outer->WidgetTree->RootWidget);
			UWidget* Supplied = Outer->WidgetTree->ConstructWidget<UWidget>(UTextBlock::StaticClass(), TEXT("Supplied"));
			UWidgetBlueprintEditorSubsystem::AddNewContentToNamedSlot(Outer, Cast<INamedSlotInterface>(InnerTemplate), TEXT("Content"), Supplied);
			LiveEditTest::Compile(Outer);

			UUserWidget* OuterInstance = CreateWidget<UUserWidget>(PIEWorld.World, Outer->GeneratedClass.Get());
			TSharedPtr<SWidget> OuterHost = OuterInstance->TakeWidget();
			UUserWidget* InnerInstance = Cast<UUserWidget>(OuterInstance->WidgetTree->FindWidget(TEXT("InnerWidget")));
			UWidget* SuppliedInstance = InnerInstance ? InnerInstance->GetContentForSlot(TEXT("Content")) : nullptr;
			TestNotNull(TEXT("fixture fills the slot"), SuppliedInstance);
			if (!SuppliedInstance)
			{
				return;
			}

			LiveEditTest::AddNamed(Inner, UTextBlock::StaticClass(), TEXT("Extra"), Inner->WidgetTree->RootWidget);
			LiveEditTest::Rebuild(InnerInstance, Inner);

			const UNamedSlot* NamedSlot = Cast<UNamedSlot>(InnerInstance->WidgetTree->FindWidget(TEXT("Content")));
			TestNotNull(TEXT("inner tree rebuilt"), InnerInstance->WidgetTree->FindWidget(TEXT("Extra")));
			TestTrue(TEXT("slot holds the parent's widget"), NamedSlot && NamedSlot->GetContent() == SuppliedInstance);
			TestTrue(TEXT("binding kept"), InnerInstance->GetContentForSlot(TEXT("Content")) == SuppliedInstance);
			OuterHost.Reset();
		});
	});

	Describe("IsLiveRebuildInProgress", [this]()
	{
		It("is true for a widget rebuilt from its widget tree from its Destruct to its Construct, and false for the widgets inside it", [this]()
		{
			UWidgetBlueprint* Inner = LiveEditTest::CreateBlueprint(TEXT("ProbeInner"));
			LiveEditTest::Compile(Inner);
			UWidgetBlueprint* Outer = LiveEditTest::CreateBlueprint(TEXT("ProbeOuter"));
			LiveEditTest::AddNamed(Outer, Inner->GeneratedClass.Get(), TEXT("InnerWidget"), Outer->WidgetTree->RootWidget);
			LiveEditTest::Compile(Outer);
			UUserWidget* OuterInstance = CreateWidget<UUserWidget>(PIEWorld.World, Outer->GeneratedClass.Get());
			TSharedPtr<SWidget> OuterHost = OuterInstance->TakeWidget();
			const UWidget* OldInner = OuterInstance->GetWidgetFromName(TEXT("InnerWidget"));

			LiveEditTest::FLiveRebuildProbe Probe;
			LiveEditTest::Rebuild(OuterInstance, Outer);

			const UWidget* NewInner = OuterInstance->GetWidgetFromName(TEXT("InnerWidget"));
			TestTrue(TEXT("the widget inside is a new object"), OldInner && NewInner && NewInner != OldInner);
			TestEqual(TEXT("the rebuilt widget"), Probe.Describe(FObjectKey(OuterInstance)), TEXT("Destruct true, Construct true"));
			TestEqual(TEXT("the new widget inside"), Probe.Describe(FObjectKey(NewInner)), TEXT("Construct false"));
			TestEqual(TEXT("no widget inside sees a rebuild in progress"), Probe.CountOthers({ FObjectKey(OuterInstance) }).Value, 0);
			TestFalse(TEXT("false after the rebuild"), UUserWidget::IsLiveRebuildInProgress(OuterInstance));
			OuterHost.Reset();
			OuterInstance->ReleaseSlateResources(true);
		});

		It("is false while no rebuild runs and after a rebuild returns early", [this]()
		{
			TestFalse(TEXT("false without a rebuild"), UUserWidget::IsLiveRebuildInProgress(Instance));
			TestFalse(TEXT("false for null"), UUserWidget::IsLiveRebuildInProgress(nullptr));

			LiveEditTest::FLiveRebuildProbe Probe;
			TestFalse(TEXT("ReinitializeFromWidgetTree reports the refusal"), Instance->ReinitializeFromWidgetTree(nullptr, {}));
			TestFalse(TEXT("false after ReinitializeFromWidgetTree returned early"), UUserWidget::IsLiveRebuildInProgress(Instance));
			TestFalse(TEXT("ReinitializeFromReplacedWidget reports the refusal"), Instance->ReinitializeFromReplacedWidget(*Instance));
			TestFalse(TEXT("false after ReinitializeFromReplacedWidget returned early"), UUserWidget::IsLiveRebuildInProgress(Instance));
			TestEqual(TEXT("an early return destructs nothing"), Probe.Records.Num(), 0);
		});
	});

	Describe("ReinitializeFromReplacedWidget", [this]()
	{
		It("moves the outer SObjectWidget, player context and viewport slot to the replacing object", [this]()
		{
			UGameViewportSubsystem* ViewportSubsystem = UGameViewportSubsystem::Get();
			FGameViewportWidgetSlot ViewportSlot;
			ViewportSlot.ZOrder = 7;
			ViewportSubsystem->SetWidgetSlot(Instance, ViewportSlot);
			ULocalPlayer* Player = NewObject<ULocalPlayer>(GEngine);
			Instance->SetPlayerContext(FLocalPlayerContext(Player, PIEWorld.World));

			UUserWidget* Replacement = NewObject<UUserWidget>(Instance->GetOuter(), Blueprint->GeneratedClass);
			LiveEditTest::FLifetimeCounter OldCounter(Instance);
			LiveEditTest::FLifetimeCounter NewCounter(Replacement);

			Replacement->ReinitializeFromReplacedWidget(*Instance);

			TestTrue(TEXT("replacement owns the host"), LiveEditTest::GetHost(Replacement) == Host);
			TestTrue(TEXT("host routes to the replacement"), Host->GetWidgetObject() == Replacement);
			TestFalse(TEXT("old object has no Slate"), Instance->GetCachedWidget().IsValid());
			const UWidget* ReplacementRoot = Replacement->GetRootWidget();
			TestTrue(TEXT("host shows the replacement's root"), ReplacementRoot && LiveEditTest::GetHostedContent(Host) == ReplacementRoot->GetCachedWidget());
			TestTrue(TEXT("player context copied"), Replacement->GetPlayerContext().GetLocalPlayer() == Player && Replacement->GetPlayerContext().GetWorld() == PIEWorld.World);
			TestEqual(TEXT("viewport slot moved"), ViewportSubsystem->GetWidgetSlot(Replacement).ZOrder, 7);
			TestEqual(TEXT("old object left the viewport"), ViewportSubsystem->GetWidgetSlot(Instance).ZOrder, FGameViewportWidgetSlot().ZOrder);
			TestEqual(TEXT("old object destructed"), OldCounter.Destructs, 1);
			TestEqual(TEXT("replacement constructed"), NewCounter.Constructs, 1);

			ViewportSubsystem->RemoveWidget(Replacement);
			Host.Reset();
			Replacement->ReleaseSlateResources(true);
		});
	});
}

// ============================================================================
// Sync
// ============================================================================

namespace UE::UMGLiveEdit::Tests::Private
{
	template<typename WidgetType>
	WidgetType* FindLive(const UUserWidget* Instance, const TCHAR* Name)
	{
		return Instance && Instance->WidgetTree ? Cast<WidgetType>(Instance->WidgetTree->FindWidget(FName(Name))) : nullptr;
	}

	FString GetLiveText(const UUserWidget* Instance, const TCHAR* Name)
	{
		const UTextBlock* TextBlock = FindLive<UTextBlock>(Instance, Name);
		return TextBlock ? TextBlock->GetText().ToString() : FString(TEXT("<missing>"));
	}

	/** Returns the text the live TextBlock's Slate widget draws. */
	FString GetDrawnText(const UUserWidget* Instance, const TCHAR* Name)
	{
		const UTextBlock* TextBlock = FindLive<UTextBlock>(Instance, Name);
		const TSharedPtr<SWidget> TextWidget = TextBlock ? TextBlock->GetCachedWidget() : TSharedPtr<SWidget>();
		return TextWidget ? StaticCastSharedPtr<STextBlock>(TextWidget)->GetText().ToString() : FString(TEXT("<not drawn>"));
	}

	void SetTemplateText(UWidgetBlueprint* Blueprint, const TCHAR* Name, const TCHAR* Text)
	{
		UTextBlock* TextBlock = Cast<UTextBlock>(FindSource(Blueprint, Name));
		TextBlock->Modify();
		TextBlock->SetText(FText::FromString(Text));
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}

	/** A design-time preview of a widget blueprint as the designer builds it, with its Slate widgets built. */
	struct FDesignerPreview
	{
		UE_NONCOPYABLE(FDesignerPreview);

		explicit FDesignerPreview(UWidgetBlueprint* Blueprint)
		{
			FWidgetBlueprintEditorUtils::FCreateWidgetFromBlueprintParams Params;
			Params.FlagsToApply = EWidgetDesignFlags::Designing;
			Widget = FWidgetBlueprintEditorUtils::CreateUserWidgetFromBlueprint(GetTransientPackage(), Blueprint, Params);
			SlateWidget = Widget->TakeWidget();
		}

		~FDesignerPreview()
		{
			SlateWidget.Reset();
			FWidgetBlueprintEditorUtils::DestroyUserWidget(Widget);
		}

		/** Sets a preview TextBlock's text and broadcasts the property change the details panel sends for it. */
		void SetText(const TCHAR* Name, const TCHAR* Text, EPropertyChangeType::Type ChangeType) const
		{
			UTextBlock* TextBlock = FindLive<UTextBlock>(Widget, Name);
			TextBlock->SetText(FText::FromString(Text));
			FPropertyChangedEvent Event(FindFProperty<FProperty>(UTextBlock::StaticClass(), TEXT("Text")), ChangeType);
			FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(TextBlock, Event);
		}

		UUserWidget* Widget = nullptr;
		TSharedPtr<SWidget> SlateWidget;
	};

	/** Adds an empty animation the way the designer's Animations tab does; a compile adds its variable. */
	UWidgetAnimation* AddAnimation(UWidgetBlueprint* Blueprint, const TCHAR* Name)
	{
		UWidgetAnimation* Animation = NewObject<UWidgetAnimation>(Blueprint, FName(Name), RF_Transactional);
		Animation->MovieScene = NewObject<UMovieScene>(Animation, FName(Name), RF_Transactional);
		Blueprint->Animations.Add(Animation);
		Blueprint->OnVariableAdded(Animation->GetFName());
		return Animation;
	}

	/** Adds a call node for Function to the event graph of Blueprint without connecting it. */
	UK2Node_CallFunction* AddCallNode(UWidgetBlueprint* Blueprint, UFunction* Function)
	{
		FGraphNodeCreator<UK2Node_CallFunction> NodeCreator(*FBlueprintEditorUtils::FindEventGraph(Blueprint));
		UK2Node_CallFunction* CallNode = NodeCreator.CreateNode();
		CallNode->SetFromFunction(Function);
		NodeCreator.Finalize();
		return CallNode;
	}

	/** Calls Function from the UUserWidget event EventName of Blueprint and returns the call node. */
	UK2Node_CallFunction* AddEventCall(UWidgetBlueprint* Blueprint, FName EventName, UFunction* Function)
	{
		UEdGraph* EventGraph = FBlueprintEditorUtils::FindEventGraph(Blueprint);
		UK2Node_Event* EventNode = FBlueprintEditorUtils::FindOverrideForFunction(Blueprint, UUserWidget::StaticClass(), EventName);
		if (!EventNode)
		{
			int32 NodePosY = 0;
			EventNode = FKismetEditorUtilities::AddDefaultEventNode(Blueprint, EventGraph, EventName, UUserWidget::StaticClass(), NodePosY);
		}
		EventNode->SetEnabledState(ENodeEnabledState::Enabled, false);

		UK2Node_CallFunction* CallNode = AddCallNode(Blueprint, Function);
		EventGraph->GetSchema()->TryCreateConnection(EventNode->FindPinChecked(UEdGraphSchema_K2::PN_Then), CallNode->GetExecPin());
		return CallNode;
	}

	/** A widget blueprint whose PreConstruct shows its instance-editable string Caption in the TextBlock Shown and adds one list entry extension. */
	UWidgetBlueprint* CreatePreConstructBlueprint(const TCHAR* Prefix)
	{
		UWidgetBlueprint* Blueprint = CreateBlueprint(Prefix, UUserWidget::StaticClass(), UCanvasPanel::StaticClass());
		UTextBlock* Shown = Cast<UTextBlock>(AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Shown"), Blueprint->WidgetTree->RootWidget));
		Shown->SetText(INVTEXT("Template"));
		Shown->bIsVariable = true;
		const FName CaptionName(TEXT("Caption"));
		FEdGraphPinType StringType;
		StringType.PinCategory = UEdGraphSchema_K2::PC_String;
		FBlueprintEditorUtils::AddMemberVariable(Blueprint, CaptionName, StringType, TEXT("Default"));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(Blueprint, CaptionName, false);

		UEdGraph* EventGraph = FBlueprintEditorUtils::FindEventGraph(Blueprint);
		FGraphNodeCreator<UK2Node_VariableGet> GetShownCreator(*EventGraph);
		UK2Node_VariableGet* GetShown = GetShownCreator.CreateNode();
		GetShown->VariableReference.SetSelfMember(Shown->GetFName());
		GetShownCreator.Finalize();
		FGraphNodeCreator<UK2Node_VariableGet> GetCaptionCreator(*EventGraph);
		UK2Node_VariableGet* GetCaption = GetCaptionCreator.CreateNode();
		GetCaption->VariableReference.SetSelfMember(CaptionName);
		GetCaptionCreator.Finalize();
		UK2Node_CallFunction* ToText = AddCallNode(Blueprint,
			UKismetTextLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetTextLibrary, Conv_StringToText)));
		UK2Node_CallFunction* SetText = AddEventCall(Blueprint, GET_FUNCTION_NAME_CHECKED(UUserWidget, PreConstruct),
			UTextBlock::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UTextBlock, SetText)));
		UK2Node_CallFunction* Count = AddCallNode(Blueprint, UUserWidget::StaticClass()->FindFunctionByName(TEXT("AddExtension")));
		Count->FindPinChecked(TEXT("InExtensionType"))->DefaultObject = UListEntryEventExtension::StaticClass();
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		Schema->TryCreateConnection(GetShown->FindPinChecked(Shown->GetFName()), SetText->FindPinChecked(UEdGraphSchema_K2::PN_Self));
		Schema->TryCreateConnection(GetCaption->FindPinChecked(CaptionName), ToText->FindPinChecked(TEXT("InString")));
		Schema->TryCreateConnection(ToText->GetReturnValuePin(), SetText->FindPinChecked(TEXT("InText")));
		Schema->TryCreateConnection(SetText->FindPinChecked(UEdGraphSchema_K2::PN_Then), Count->GetExecPin());
		Compile(Blueprint);
		return Blueprint;
	}

	/** Returns how many times PreConstruct ran on a widget of CreatePreConstructBlueprint. */
	int32 CountPreConstructRuns(const UUserWidget* Widget)
	{
		return Widget ? Widget->GetExtensions(UListEntryEventExtension::StaticClass()).Num() : 0;
	}

	/** Sets Caption on a class default object or a template widget as the details panel does, which propagates it to inheriting instances. */
	void SetCaption(UObject* Object, const TCHAR* Caption)
	{
		const FProperty* CaptionProperty = FindFProperty<FProperty>(Object->GetClass(), TEXT("Caption"));
		const FString Value(Caption);
		PropertyAccessUtil::SetPropertyValue_Object(CaptionProperty, Object, CaptionProperty, &Value, INDEX_NONE,
			PropertyAccessUtil::EditorReadOnlyFlags,
			EPropertyAccessChangeNotifyMode::Always);
	}

	FString GetCaption(const UObject* Object)
	{
		const FStrProperty* CaptionProperty = FindFProperty<FStrProperty>(Object->GetClass(), TEXT("Caption"));
		return CaptionProperty ? CaptionProperty->GetPropertyValue_InContainer(Object) : FString(TEXT("<missing>"));
	}

	/** A PIE instance of Class, with Caption set first when given, whose Slate widget is built for its lifetime. */
	struct FDrawnInstance
	{
		UE_NONCOPYABLE(FDrawnInstance);

		FDrawnInstance(UWorld* World, UClass* Class, const TCHAR* Caption = nullptr)
			: Widget(CreateWidget<UUserWidget>(World, Class))
		{
			if (const FStrProperty* CaptionProperty = Caption ? FindFProperty<FStrProperty>(Class, TEXT("Caption")) : nullptr)
			{
				CaptionProperty->SetPropertyValue_InContainer(Widget, Caption);
			}
			SlateWidget = Widget->TakeWidget();
		}

		~FDrawnInstance()
		{
			SlateWidget.Reset();
			Widget->ReleaseSlateResources(true);
		}

		UUserWidget* Widget = nullptr;
		TSharedPtr<SWidget> SlateWidget;
	};
}

BEGIN_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_Sync, "UMG.Editor.LiveEdit.Sync", LiveEditTest::Flags)
	LiveEditTest::FLiveEditSwitch Switch;
	LiveEditTest::FFakePIEWorld PIEWorld;
	UWidgetBlueprintLiveEditSubsystem* Subsystem = nullptr;
	TUniquePtr<FWidgetBlueprintLiveEditSync> Sync;
	bool bWasPIERunning = false;
	UWidgetBlueprint* Blueprint = nullptr;
	UUserWidget* Instance = nullptr;
	TSharedPtr<SObjectWidget> Host;
END_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_Sync)

void FWidgetBlueprintLiveEditSpec_Sync::Define()
{
	BeforeEach([this]()
	{
		Switch.TurnOn();
		PIEWorld.Create();
		Subsystem = GEditor->GetEditorSubsystem<UWidgetBlueprintLiveEditSubsystem>();
		bWasPIERunning = GEditor->IsPlayingSessionInEditor();
		Subsystem->HandlePIEStarted(false);
		Sync = MakeUnique<FWidgetBlueprintLiveEditSync>(*Subsystem);
		Sync->Start();

		Blueprint = LiveEditTest::CreateBlueprint(TEXT("SyncTree"), UUserWidget::StaticClass(), UCanvasPanel::StaticClass());
		UWidget* Root = Blueprint->WidgetTree->RootWidget;
		UTextBlock* Label = Cast<UTextBlock>(LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Label"), Root));
		Label->SetText(INVTEXT("Base"));
		Cast<UCanvasPanelSlot>(Label->Slot)->SetPosition(FVector2D(10.0, 10.0));
		UWidget* Box = LiveEditTest::AddNamed(Blueprint, UVerticalBox::StaticClass(), TEXT("Box"), Root);
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("First"), Box);
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Second"), Box);
		LiveEditTest::Compile(Blueprint);

		Instance = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		const TSharedRef<SWidget> TakenWidget = Instance->TakeWidget();
		Host = LiveEditTest::GetHost(Instance);
	});

	AfterEach([this]()
	{
		Sync.Reset();
		if (bWasPIERunning)
		{
			Subsystem->HandlePIEStarted(false);
		}
		else
		{
			Subsystem->HandlePIEEnded(false);
		}
		// A compile replaces the instance, and the host routes to whichever object is current.
		if (UUserWidget* Live = Host ? Host->GetWidgetObject() : nullptr)
		{
			Live->ReleaseSlateResources(true);
		}
		Host.Reset();
		Instance = nullptr;
		Blueprint = nullptr;
		PIEWorld.Destroy();
		Switch.Restore();
	});

	It("leaves the live widgets untouched by a property edit until Compile, then draws it", [this]()
	{
		UTextBlock* LiveLabel = LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Label"));
		const UWidgetTree* LiveTree = Instance->WidgetTree;
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		Cast<UCanvasPanelSlot>(LiveEditTest::FindSource(Blueprint, TEXT("Label"))->Slot)->SetPosition(FVector2D(250.0, 120.0));
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		Sync->Flush();

		TestTrue(TEXT("same live tree"), Instance->WidgetTree == LiveTree);
		TestTrue(TEXT("same live widget"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Label")) == LiveLabel);
		TestEqual(TEXT("drawn text waits for Compile"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Base")));
		const UCanvasPanelSlot* LiveSlot = LiveLabel ? Cast<UCanvasPanelSlot>(LiveLabel->Slot) : nullptr;
		TestTrue(TEXT("live slot waits for Compile"), LiveSlot && LiveSlot->GetPosition().Equals(FVector2D(10.0, 10.0)));

		LiveEditTest::Compile(Blueprint);
		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("the compile rebuilt the widget behind the same host"), Live && Live != Instance);
		TestEqual(TEXT("drawn text after Compile"), LiveEditTest::GetDrawnText(Live, TEXT("Label")), FString(TEXT("Edited")));
		const UTextBlock* CompiledLabel = LiveEditTest::FindLive<UTextBlock>(Live, TEXT("Label"));
		const UCanvasPanelSlot* CompiledSlot = CompiledLabel ? Cast<UCanvasPanelSlot>(CompiledLabel->Slot) : nullptr;
		TestTrue(TEXT("live slot after Compile"), CompiledSlot && CompiledSlot->GetPosition().Equals(FVector2D(250.0, 120.0)));
	});

	It("leaves the live slot alone after a designer nudge until Compile", [this]()
	{
		UTextBlock* LiveLabel = LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Label"));
		const UWidgetTree* LiveTree = Instance->WidgetTree;
		{
			FScopedTransaction Transaction(INVTEXT("LiveEditSyncNudge"));
			UPanelSlot* TemplateSlot = LiveEditTest::FindSource(Blueprint, TEXT("Label"))->Slot;
			TestTrue(TEXT("nudged"), TemplateSlot->NudgeByDesigner(FVector2D(1.0, 0.0), TOptional<int32>()));
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
		}
		Sync->Flush();

		const UCanvasPanelSlot* LiveSlot = LiveLabel ? Cast<UCanvasPanelSlot>(LiveLabel->Slot) : nullptr;
		const FVector2D Nudged = Cast<UCanvasPanelSlot>(LiveEditTest::FindSource(Blueprint, TEXT("Label"))->Slot)->GetPosition();
		TestFalse(TEXT("the nudge moved the template"), Nudged.Equals(FVector2D(10.0, 10.0)));
		TestTrue(TEXT("no rebuild"), Instance->WidgetTree == LiveTree);
		TestTrue(TEXT("live slot waits for Compile"), LiveSlot && LiveSlot->GetPosition().Equals(FVector2D(10.0, 10.0)));
	});

	It("rebuilds the same instance behind the same outer Slate widget after add, delete, reparent and reorder", [this]()
	{
		UPanelWidget* Box = Cast<UPanelWidget>(LiveEditTest::FindSource(Blueprint, TEXT("Box")));
		FText Error;
		LiveEditTest::AddNamed(Blueprint, UImage::StaticClass(), TEXT("Icon"), Box, 0);
		TestTrue(TEXT("reparent Label into Box"), UWidgetBlueprintEditorSubsystem::MoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Label")), Box, INDEX_NONE, Error));
		TestTrue(TEXT("reorder First to the end"), UWidgetBlueprintEditorSubsystem::MoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("First")), Box, INDEX_NONE, Error));
		TestTrue(TEXT("delete Second"), UWidgetBlueprintEditorSubsystem::RemoveWidget(Blueprint, LiveEditTest::FindSource(Blueprint, TEXT("Second")), Error));
		const FString Expected = LiveEditTest::Describe(Blueprint->WidgetTree->RootWidget);
		TestNotEqual(TEXT("live tree differs before the flush"), LiveEditTest::Describe(Instance->GetRootWidget()), Expected);

		Sync->Flush();

		TestEqual(TEXT("live tree"), LiveEditTest::Describe(Instance->GetRootWidget()), Expected);
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Instance) == Host);
		TestTrue(TEXT("host routes to the same object"), Host->GetWidgetObject() == Instance);
		const UWidget* NewRoot = Instance->GetRootWidget();
		TestTrue(TEXT("host shows the new root"), NewRoot && LiveEditTest::GetHostedContent(Host) == NewRoot->GetCachedWidget());
		TestTrue(TEXT("still a live instance"), Subsystem->GetLiveInstances(Blueprint).Contains(Instance));
	});

	It("carries the property edits made since the last compile into a structural rebuild", [this]()
	{
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		Sync->Flush();
		TestEqual(TEXT("the property edit alone waits for Compile"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Base")));

		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();
		TestNotNull(TEXT("rebuilt with the added widget"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));
		TestEqual(TEXT("the rebuild draws the earlier property edit"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Edited")));
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Instance) == Host);
	});

	It("rebuilds a user widget nested in another blueprint after a structural edit of its class, with the property edits made before it", [this]()
	{
		UWidgetBlueprint* Inner = LiveEditTest::CreateBlueprint(TEXT("SyncInner"), UUserWidget::StaticClass(), UCanvasPanel::StaticClass());
		Cast<UTextBlock>(LiveEditTest::AddNamed(Inner, UTextBlock::StaticClass(), TEXT("Label"), Inner->WidgetTree->RootWidget))->SetText(INVTEXT("Base"));
		LiveEditTest::Compile(Inner);
		UWidgetBlueprint* Outer = LiveEditTest::CreateBlueprint(TEXT("SyncOuter"), UUserWidget::StaticClass(), UCanvasPanel::StaticClass());
		LiveEditTest::AddNamed(Outer, Inner->GeneratedClass.Get(), TEXT("Nested"), Outer->WidgetTree->RootWidget);
		LiveEditTest::Compile(Outer);

		UUserWidget* OuterInstance = CreateWidget<UUserWidget>(PIEWorld.World, Outer->GeneratedClass.Get());
		TSharedPtr<SWidget> OuterHost = OuterInstance->TakeWidget();
		UUserWidget* Nested = LiveEditTest::FindLive<UUserWidget>(OuterInstance, TEXT("Nested"));
		const TSharedPtr<SObjectWidget> NestedHost = Nested ? LiveEditTest::GetHost(Nested) : TSharedPtr<SObjectWidget>();
		TestTrue(TEXT("fixture has a drawn nested instance"), NestedHost.IsValid());
		if (!NestedHost)
		{
			return;
		}
		const UTextBlock* NestedLabel = LiveEditTest::FindLive<UTextBlock>(Nested, TEXT("Label"));

		LiveEditTest::SetTemplateText(Inner, TEXT("Label"), TEXT("Edited"));
		Sync->Flush();

		TestEqual(TEXT("nested text waits for Compile"), LiveEditTest::GetDrawnText(Nested, TEXT("Label")), FString(TEXT("Base")));
		TestTrue(TEXT("nested Label untouched"), LiveEditTest::FindLive<UTextBlock>(Nested, TEXT("Label")) == NestedLabel);

		LiveEditTest::AddNamed(Inner, UTextBlock::StaticClass(), TEXT("Extra"), Inner->WidgetTree->RootWidget);
		Sync->Flush();

		TestNotNull(TEXT("nested instance has the added widget"), LiveEditTest::FindLive<UTextBlock>(Nested, TEXT("Extra")));
		TestTrue(TEXT("same nested object in the outer tree"), LiveEditTest::FindLive<UUserWidget>(OuterInstance, TEXT("Nested")) == Nested);
		TestTrue(TEXT("same nested SObjectWidget"), LiveEditTest::GetHost(Nested) == NestedHost);
		TestEqual(TEXT("nested text survives the rebuild"), LiveEditTest::GetDrawnText(Nested, TEXT("Label")), FString(TEXT("Edited")));
		OuterHost.Reset();
		OuterInstance->ReleaseSlateResources(true);
	});

	It("brings an instance created after an edit up to date at the next flush", [this]()
	{
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();

		UUserWidget* Late = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		TSharedPtr<SWidget> LateHost = Late->TakeWidget();
		TestEqual(TEXT("built from the compiled class"), LiveEditTest::GetLiveText(Late, TEXT("Label")), FString(TEXT("Base")));

		Sync->Flush();

		TestEqual(TEXT("late instance text"), LiveEditTest::GetDrawnText(Late, TEXT("Label")), FString(TEXT("Edited")));
		TestNotNull(TEXT("late instance has the added widget"), LiveEditTest::FindLive<UTextBlock>(Late, TEXT("Added")));
		TestEqual(TEXT("late instance tree"),
			LiveEditTest::Describe(Late->GetRootWidget()), LiveEditTest::Describe(Blueprint->WidgetTree->RootWidget));
		LateHost.Reset();
		Late->ReleaseSlateResources(true);
	});

	It("changes nothing while the switch is off", [this]()
	{
		LiveEditTest::GetLiveEditVariable()->Set(false, ECVF_SetByConsole);
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();

		TestFalse(TEXT("subsystem not listening"), Subsystem->IsListening());
		TestEqual(TEXT("live text"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Base")));
		TestNull(TEXT("no added widget"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));
	});

	It("leaves design-time previews alone", [this]()
	{
		FWidgetBlueprintEditorUtils::FCreateWidgetFromBlueprintParams PreviewParams;
		PreviewParams.FlagsToApply = EWidgetDesignFlags::Designing;
		UUserWidget* Preview = FWidgetBlueprintEditorUtils::CreateUserWidgetFromBlueprint(GetTransientPackage(), Blueprint, PreviewParams);
		TSharedPtr<SWidget> PreviewHost = Preview->TakeWidget();
		UTextBlock* PreviewLabel = LiveEditTest::FindLive<UTextBlock>(Preview, TEXT("Label"));
		PreviewLabel->SetText(INVTEXT("PreviewOnly"));
		PreviewLabel->PostEditChange();

		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();

		TestEqual(TEXT("live instance updated"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Edited")));
		TestTrue(TEXT("preview keeps its widgets"), LiveEditTest::FindLive<UTextBlock>(Preview, TEXT("Label")) == PreviewLabel);
		TestEqual(TEXT("preview keeps its text"), LiveEditTest::GetLiveText(Preview, TEXT("Label")), FString(TEXT("PreviewOnly")));
		TestNull(TEXT("preview not rebuilt"), LiveEditTest::FindLive<UTextBlock>(Preview, TEXT("Added")));
		PreviewHost.Reset();
		FWidgetBlueprintEditorUtils::DestroyUserWidget(Preview);
	});

	It("records no PIE object when the edits and the flush run inside a transaction", [this]()
	{
		FScopedTransaction Transaction(INVTEXT("LiveEditSyncTransaction"));
		TestNotNull(TEXT("a transaction is open"), GUndo);
		if (!GUndo)
		{
			return;
		}

		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		Sync->Flush();
		TestEqual(TEXT("the property edit waits for Compile"), LiveEditTest::GetLiveText(Instance, TEXT("Label")), FString(TEXT("Base")));
		TestFalse(TEXT("live Label not recorded"), GUndo->ContainsObject(LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Label"))));

		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();
		TestNotNull(TEXT("rebuild applied"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));
		TestFalse(TEXT("instance not recorded"), GUndo->ContainsObject(Instance));
		TestFalse(TEXT("live tree not recorded"), GUndo->ContainsObject(Instance->WidgetTree));
		Instance->WidgetTree->ForEachWidget([this](UWidget* Widget)
		{
			TestFalse(*FString::Printf(TEXT("live %s not recorded"), *Widget->GetName()), GUndo->ContainsObject(Widget) || (Widget->Slot && GUndo->ContainsObject(Widget->Slot)));
		});
		TestTrue(TEXT("the template edit is recorded"), GUndo->ContainsObject(LiveEditTest::FindSource(Blueprint, TEXT("Label"))));
	});

	It("rebuilds live widgets on undo and redo of a structural edit and leaves them alone on undo and redo of a property-only edit", [this]()
	{
		const UWidgetTree* LiveTree = Instance->WidgetTree;
		{
			FScopedTransaction Transaction(INVTEXT("LiveEditSyncUndo"));
			LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		}
		Sync->Flush();
		TestTrue(TEXT("undone"), GEditor->UndoTransaction());
		Sync->Flush();
		TestEqual(TEXT("template reverted"),
			Cast<UTextBlock>(LiveEditTest::FindSource(Blueprint, TEXT("Label")))->GetText().ToString(), FString(TEXT("Base")));
		TestTrue(TEXT("redone"), GEditor->RedoTransaction());
		Sync->Flush();
		TestEqual(TEXT("template redone"),
			Cast<UTextBlock>(LiveEditTest::FindSource(Blueprint, TEXT("Label")))->GetText().ToString(), FString(TEXT("Edited")));
		TestTrue(TEXT("no rebuild for a property edit, its undo or its redo"), Instance->WidgetTree == LiveTree);
		TestEqual(TEXT("live text after the property redo waits for Compile"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Base")));

		{
			FScopedTransaction Transaction(INVTEXT("LiveEditSyncStructuralUndo"));
			LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		}
		Sync->Flush();
		TestNotNull(TEXT("the structural edit rebuilt the instance"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));
		TestTrue(TEXT("structural edit undone"), GEditor->UndoTransaction());
		Sync->Flush();
		TestNull(TEXT("the structural undo rebuilt it without the widget"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));
		TestTrue(TEXT("structural edit redone"), GEditor->RedoTransaction());
		Sync->Flush();
		TestNotNull(TEXT("the structural redo rebuilt it with the widget"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));
		TestEqual(TEXT("the rebuilds draw the source tree's text"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Edited")));
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Instance) == Host);
	});

	It("reverts live instances that inherit a class default on undo, reapplies it on redo and keeps overrides", [this]()
	{
		UUserWidget* Overriding = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		TSharedPtr<SWidget> OverridingHost = Overriding->TakeWidget();
		Overriding->SetColorAndOpacity(FLinearColor::Green);
		UUserWidget* DefaultObject = Blueprint->GeneratedClass->GetDefaultObject<UUserWidget>();
		const FProperty* ColorProperty = FindFProperty<FProperty>(UUserWidget::StaticClass(), TEXT("ColorAndOpacity"));
		{
			FScopedTransaction Transaction(INVTEXT("LiveEditSyncDefaultUndo"));
			const FLinearColor Red = FLinearColor::Red;
			PropertyAccessUtil::SetPropertyValue_Object(ColorProperty, DefaultObject, ColorProperty, &Red, INDEX_NONE,
				PropertyAccessUtil::EditorReadOnlyFlags, EPropertyAccessChangeNotifyMode::Always);
		}
		TestTrue(TEXT("the engine propagated the edit"), Instance->GetColorAndOpacity() == FLinearColor::Red);
		Sync->Flush();
		TestTrue(TEXT("drawn red"), Host->GetColorAndOpacity() == FLinearColor::Red);
		TestTrue(TEXT("override kept after the edit"), Overriding->GetColorAndOpacity() == FLinearColor::Green);

		TestTrue(TEXT("undone"), GEditor->UndoTransaction());
		Sync->Flush();
		TestTrue(TEXT("class default reverted"), DefaultObject->GetColorAndOpacity() == FLinearColor::White);
		TestTrue(TEXT("live instance reverted"), Instance->GetColorAndOpacity() == FLinearColor::White);
		TestTrue(TEXT("drawn white"), Host->GetColorAndOpacity() == FLinearColor::White);
		TestTrue(TEXT("override kept after undo"), Overriding->GetColorAndOpacity() == FLinearColor::Green);

		TestTrue(TEXT("redone"), GEditor->RedoTransaction());
		Sync->Flush();
		TestTrue(TEXT("live instance red again"), Instance->GetColorAndOpacity() == FLinearColor::Red);
		TestTrue(TEXT("drawn red again"), Host->GetColorAndOpacity() == FLinearColor::Red);
		TestTrue(TEXT("override kept after redo"), Overriding->GetColorAndOpacity() == FLinearColor::Green);
		OverridingHost.Reset();
		Overriding->ReleaseSlateResources(true);
	});

	It("writes nothing into live widgets for interactive changes of a preview widget, its slot and a template widget", [this]()
	{
		LiveEditTest::FDesignerPreview Preview(Blueprint);
		UTextBlock* LiveLabel = LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Label"));
		const UWidgetTree* LiveTree = Instance->WidgetTree;
		Preview.SetText(TEXT("Label"), TEXT("Dragged"), EPropertyChangeType::Interactive);
		UCanvasPanelSlot* PreviewSlot = Cast<UCanvasPanelSlot>(LiveEditTest::FindLive<UTextBlock>(Preview.Widget, TEXT("Label"))->Slot);
		PreviewSlot->SetPosition(FVector2D(250.0, 120.0));
		FPropertyChangedEvent SlotEvent(FindFProperty<FProperty>(UCanvasPanelSlot::StaticClass(), TEXT("LayoutData")), EPropertyChangeType::Interactive);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(PreviewSlot, SlotEvent);
		UTextBlock* TemplateLabel = Cast<UTextBlock>(LiveEditTest::FindSource(Blueprint, TEXT("Label")));
		TemplateLabel->SetText(INVTEXT("TemplateDragged"));
		FPropertyChangedEvent TemplateEvent(FindFProperty<FProperty>(UTextBlock::StaticClass(), TEXT("Text")), EPropertyChangeType::Interactive);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(TemplateLabel, TemplateEvent);
		Sync->Flush();

		TestTrue(TEXT("no rebuild"), Instance->WidgetTree == LiveTree);
		TestEqual(TEXT("drawn text unchanged"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Base")));
		const UCanvasPanelSlot* LiveSlot = LiveLabel ? Cast<UCanvasPanelSlot>(LiveLabel->Slot) : nullptr;
		TestTrue(TEXT("live slot unchanged"), LiveSlot && LiveSlot->GetPosition().Equals(FVector2D(10.0, 10.0)));
	});

	It("leaves live animation variables on the compiled animations until Compile", [this]()
	{
		UWidgetAnimation* Animation = LiveEditTest::AddAnimation(Blueprint, TEXT("Fade"));
		LiveEditTest::Compile(Blueprint);
		UUserWidget* Live = Host->GetWidgetObject();
		UWidgetBlueprintGeneratedClass* GeneratedClass = Cast<UWidgetBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		UWidgetAnimation* Compiled = GeneratedClass->Animations.Num() == 1 ? GeneratedClass->Animations[0].Get() : nullptr;
		TestTrue(TEXT("the compiled instance plays the compiled animation"), Compiled && LiveEditTest::GetVariable(Live, TEXT("Fade")) == Compiled);

		UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		AssetEditors->OpenEditorForAsset(Blueprint);
		// The widget blueprint editor replaces the class's copies whenever the sequencer edits an animation.
		UWidgetAnimation* Copy = DuplicateObject<UWidgetAnimation>(Animation, GeneratedClass);
		GeneratedClass->Animations = { Copy };
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		Sync->Flush();
		TestTrue(TEXT("the variable keeps the compiled animation after a sequencer copy"), LiveEditTest::GetVariable(Live, TEXT("Fade")) == Compiled);

		// A scripted key or track edit, or an undo, marks the animation changed outside the sequencer.
		Animation->MarkAsChanged();
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		Sync->Flush();
		TestTrue(TEXT("the class keeps the editor's copy"), GeneratedClass->Animations.Num() == 1 && GeneratedClass->Animations[0] == Copy);
		TestTrue(TEXT("the variable keeps the compiled animation after a key edit"), LiveEditTest::GetVariable(Live, TEXT("Fade")) == Compiled);

		LiveEditTest::Compile(Blueprint);
		UUserWidget* Recompiled = Host->GetWidgetObject();
		UWidgetBlueprintGeneratedClass* RecompiledClass = Cast<UWidgetBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		UWidgetAnimation* AfterCompile = RecompiledClass->Animations.Num() == 1 ? RecompiledClass->Animations[0].Get() : nullptr;
		TestTrue(TEXT("Compile points the variable at the class's new animation"),
			Recompiled && AfterCompile && AfterCompile != Compiled && LiveEditTest::GetVariable(Recompiled, TEXT("Fade")) == AfterCompile);
		AssetEditors->CloseAllEditorsForAsset(Blueprint);
	});

	It("rebuilds on a later flush when a rebuild is refused", [this]()
	{
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		// A widget still waiting for PostLoad refuses the rebuild, as one with ticking animations does.
		Instance->SetFlags(RF_NeedPostLoad);
		Sync->Flush();
		Instance->ClearFlags(RF_NeedPostLoad);
		TestNull(TEXT("refused rebuild left the old tree"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));

		Sync->Flush();
		TestNotNull(TEXT("rebuilt on the next flush without another edit"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));

		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		Sync->Flush();
		TestEqual(TEXT("a later property edit waits for Compile"), LiveEditTest::GetDrawnText(Instance, TEXT("Label")), FString(TEXT("Base")));
	});

	It("retries a refused rebuild once, then waits for the next edit", [this]()
	{
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Instance->SetFlags(RF_NeedPostLoad);
		Sync->Flush();
		Sync->Flush();
		Instance->ClearFlags(RF_NeedPostLoad);
		Sync->Flush();
		TestNull(TEXT("no third try without an edit"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));

		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Later"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();
		TestNotNull(TEXT("the next edit rebuilds the instance"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Later")));
	});

	It("rebuilds an instance of a derived blueprint after a structural edit of the content it puts in a named slot of its parent", [this]()
	{
		LiveEditTest::AddNamed(Blueprint, UNamedSlot::StaticClass(), TEXT("FillSlot"), Blueprint->WidgetTree->RootWidget);
		LiveEditTest::Compile(Blueprint);
		UWidgetBlueprint* Derived = LiveEditTest::CreateBlueprint(TEXT("SyncSlotFill"), Blueprint->GeneratedClass.Get(), nullptr);
		UWidget* Filled = Derived->WidgetTree->ConstructWidget<UWidget>(UVerticalBox::StaticClass(), TEXT("Filled"));
		UWidgetBlueprintEditorSubsystem::AddNewContentToNamedSlot(Derived, Derived->WidgetTree, TEXT("FillSlot"), Filled);
		LiveEditTest::AddNamed(Derived, UTextBlock::StaticClass(), TEXT("FilledText"), Filled);
		LiveEditTest::Compile(Derived);

		const LiveEditTest::FDrawnInstance Late(PIEWorld.World, Derived->GeneratedClass.Get());
		const UWidgetTree* CompiledTree = Late.Widget->WidgetTree;
		TestNotNull(TEXT("fixture: the instance holds the slot content"), LiveEditTest::FindLive<UTextBlock>(Late.Widget, TEXT("FilledText")));

		LiveEditTest::SetTemplateText(Derived, TEXT("FilledText"), TEXT("Edited"));
		Sync->Flush();
		TestTrue(TEXT("a property edit of the slot content waits for Compile"), Late.Widget->WidgetTree == CompiledTree);

		LiveEditTest::AddNamed(Derived, UTextBlock::StaticClass(), TEXT("Added"), LiveEditTest::FindSource(Derived, TEXT("Filled")));
		Sync->Flush();
		TestNotNull(TEXT("the widget added to the slot content is live"), LiveEditTest::FindLive<UTextBlock>(Late.Widget, TEXT("Added")));
	});

	It("brings an instance of a derived blueprint created after an edit of its parent up to date", [this]()
	{
		UWidgetBlueprint* Derived = LiveEditTest::CreateBlueprint(TEXT("SyncDerived"), Blueprint->GeneratedClass.Get(), nullptr);
		LiveEditTest::Compile(Derived);
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();

		UUserWidget* Late = CreateWidget<UUserWidget>(PIEWorld.World, Derived->GeneratedClass.Get());
		TSharedPtr<SWidget> LateHost = Late->TakeWidget();
		TestEqual(TEXT("built from the compiled parent tree"), LiveEditTest::GetLiveText(Late, TEXT("Label")), FString(TEXT("Base")));

		Sync->Flush();

		TestEqual(TEXT("late derived instance text"), LiveEditTest::GetDrawnText(Late, TEXT("Label")), FString(TEXT("Edited")));
		TestNotNull(TEXT("late derived instance has the added widget"), LiveEditTest::FindLive<UTextBlock>(Late, TEXT("Added")));
		LateHost.Reset();
		Late->ReleaseSlateResources(true);
	});

	It("draws the compiled tree behind the same host when a compile follows a structural rebuild", [this]()
	{
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();
		TestNotNull(TEXT("rebuild applied"), LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")));

		LiveEditTest::Compile(Blueprint);

		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("a new object"), Live && Live != Instance);
		if (!Live)
		{
			return;
		}
		const UWidget* Root = Live->GetRootWidget();
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Live) == Host);
		TestTrue(TEXT("host shows the new root"), Root && LiveEditTest::GetHostedContent(Host) == Root->GetCachedWidget());
		TestEqual(TEXT("live tree"), LiveEditTest::Describe(Root), LiveEditTest::Describe(Blueprint->WidgetTree->RootWidget));
		const UWidget* Added = LiveEditTest::FindLive<UWidget>(Live, TEXT("Added"));
		TestTrue(TEXT("added widget drawn"), Added && Added->GetCachedWidget().IsValid());
	});

	It("rebuilds the object a compile reinstanced on the next structural edit and leaves its properties until then", [this]()
	{
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		Sync->Flush();
		LiveEditTest::Compile(Blueprint);
		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("a new object"), Live && Live != Instance);
		if (!Live || Live == Instance)
		{
			return;
		}
		TestEqual(TEXT("compiled text"), LiveEditTest::GetDrawnText(Live, TEXT("Label")), FString(TEXT("Edited")));
		const UWidgetTree* LiveTree = Live->WidgetTree;

		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("AfterCompile"));
		Sync->Flush();
		TestEqual(TEXT("a property edit after the compile waits"), LiveEditTest::GetDrawnText(Live, TEXT("Label")), FString(TEXT("Edited")));
		TestTrue(TEXT("no rebuild"), Live->WidgetTree == LiveTree);

		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();
		TestNotNull(TEXT("the reinstanced object is rebuilt"), LiveEditTest::FindLive<UTextBlock>(Live, TEXT("Added")));
		TestEqual(TEXT("the rebuild draws the pending edit"), LiveEditTest::GetDrawnText(Live, TEXT("Label")), FString(TEXT("AfterCompile")));
		TestTrue(TEXT("the reinstanced object is live"), Subsystem->GetLiveInstances(Blueprint).Contains(Live));
	});

	It("rebuilds an instance created after an uncompiled edit from the class on the next compile", [this]()
	{
		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Edited"));
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		Sync->Flush();
		UUserWidget* Late = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		const TSharedRef<SWidget> TakenWidget = Late->TakeWidget();
		TSharedPtr<SObjectWidget> LateHost = LiveEditTest::GetHost(Late);
		Sync->Flush();
		TestNotNull(TEXT("late instance synced before the compile"), LiveEditTest::FindLive<UTextBlock>(Late, TEXT("Added")));

		LiveEditTest::Compile(Blueprint);

		UUserWidget* LiveLate = LateHost ? LateHost->GetWidgetObject() : nullptr;
		TestTrue(TEXT("late instance replaced by a new object"), LiveLate && LiveLate != Late);
		Instance = Host->GetWidgetObject();
		if (!LiveLate)
		{
			return;
		}
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(LiveLate) == LateHost);
		TestEqual(TEXT("late tree"), LiveEditTest::Describe(LiveLate->GetRootWidget()), LiveEditTest::Describe(Blueprint->WidgetTree->RootWidget));
		TestEqual(TEXT("late text"), LiveEditTest::GetDrawnText(LiveLate, TEXT("Label")), FString(TEXT("Edited")));

		LiveEditTest::SetTemplateText(Blueprint, TEXT("Label"), TEXT("Again"));
		Sync->Flush();
		TestEqual(TEXT("a later property edit waits for Compile on the late instance"), LiveEditTest::GetDrawnText(LiveLate, TEXT("Label")), FString(TEXT("Edited")));
		TestEqual(TEXT("a later property edit waits for Compile on the first instance"),
			LiveEditTest::GetDrawnText(Host->GetWidgetObject(), TEXT("Label")), FString(TEXT("Edited")));
		LateHost.Reset();
		LiveLate->ReleaseSlateResources(true);
	});
	Describe("PreConstruct", [this]()
	{
		It("runs PreConstruct once on an inheriting instance for a class default edit, its undo and its redo, as the engine does, and keeps an override", [this]()
		{
			UWidgetBlueprint* PreConstructBlueprint = LiveEditTest::CreatePreConstructBlueprint(TEXT("PreConstructDefault"));
			const LiveEditTest::FDrawnInstance Inheriting(PIEWorld.World, PreConstructBlueprint->GeneratedClass);
			const LiveEditTest::FDrawnInstance Overriding(PIEWorld.World, PreConstructBlueprint->GeneratedClass, TEXT("Own"));
			const auto ExpectStep = [this, &Inheriting, &Overriding](const TCHAR* Step, const TCHAR* Expected, int32 RunsBefore)
			{
				TestEqual(FString::Printf(TEXT("inheriting instance draws the class default after the %s"), Step),
					LiveEditTest::GetDrawnText(Inheriting.Widget, TEXT("Shown")), FString(Expected));
				TestEqual(FString::Printf(TEXT("inheriting instance ran PreConstruct once after the %s"), Step),
					LiveEditTest::CountPreConstructRuns(Inheriting.Widget) - RunsBefore, 1);
				TestEqual(FString::Printf(TEXT("override kept after the %s"), Step), LiveEditTest::GetCaption(Overriding.Widget), FString(TEXT("Own")));
				TestEqual(FString::Printf(TEXT("overriding instance draws its own value after the %s"), Step),
					LiveEditTest::GetDrawnText(Overriding.Widget, TEXT("Shown")), FString(TEXT("Own")));
			};

			int32 Runs = LiveEditTest::CountPreConstructRuns(Inheriting.Widget);
			{
				FScopedTransaction Transaction(INVTEXT("LiveEditPreConstructDefault"));
				LiveEditTest::SetCaption(PreConstructBlueprint->GeneratedClass->GetDefaultObject(), TEXT("Edited"));
			}
			Sync->Flush();
			ExpectStep(TEXT("edit"), TEXT("Edited"), Runs);

			Runs = LiveEditTest::CountPreConstructRuns(Inheriting.Widget);
			TestTrue(TEXT("undone"), GEditor->UndoTransaction());
			Sync->Flush();
			ExpectStep(TEXT("undo"), TEXT("Default"), Runs);

			Runs = LiveEditTest::CountPreConstructRuns(Inheriting.Widget);
			TestTrue(TEXT("redone"), GEditor->RedoTransaction());
			Sync->Flush();
			ExpectStep(TEXT("redo"), TEXT("Edited"), Runs);
		});

		It("runs no PreConstruct for an exposed value on a nested widget, a template edit, its undo or its redo, and draws the value after Compile", [this]()
		{
			UWidgetBlueprint* ChildBlueprint = LiveEditTest::CreatePreConstructBlueprint(TEXT("PreConstructChild"));
			UWidgetBlueprint* HostBlueprint = LiveEditTest::CreatePreConstructBlueprint(TEXT("PreConstructHost"));
			LiveEditTest::AddNamed(HostBlueprint, ChildBlueprint->GeneratedClass.Get(), TEXT("Nested"), HostBlueprint->WidgetTree->RootWidget);
			LiveEditTest::Compile(HostBlueprint);
			// A compile replaces the drawn widget, so the case keeps its host rather than the object.
			UUserWidget* LiveHost = CreateWidget<UUserWidget>(PIEWorld.World, HostBlueprint->GeneratedClass.Get());
			TSharedPtr<SWidget> LiveSlate = LiveHost->TakeWidget();
			const TSharedPtr<SObjectWidget> HostWidget = LiveEditTest::GetHost(LiveHost);
			Sync->Flush();
			const UUserWidget* Nested = LiveEditTest::FindLive<UUserWidget>(LiveHost, TEXT("Nested"));
			TestNotNull(TEXT("fixture: nested instance"), Nested);
			if (Nested)
			{
				const int32 NestedRuns = LiveEditTest::CountPreConstructRuns(Nested);
				const int32 HostRuns = LiveEditTest::CountPreConstructRuns(LiveHost);

				LiveEditTest::SetCaption(LiveEditTest::FindSource(HostBlueprint, TEXT("Nested")), TEXT("FromHost"));
				{
					FScopedTransaction Transaction(INVTEXT("LiveEditPreConstructTemplate"));
					LiveEditTest::SetTemplateText(HostBlueprint, TEXT("Shown"), TEXT("Overwritten"));
				}
				Sync->Flush();
				TestTrue(TEXT("template edit undone"), GEditor->UndoTransaction());
				Sync->Flush();
				TestTrue(TEXT("template edit redone"), GEditor->RedoTransaction());
				Sync->Flush();

				TestEqual(TEXT("nested instance keeps its compiled value"), LiveEditTest::GetDrawnText(Nested, TEXT("Shown")), FString(TEXT("Default")));
				TestEqual(TEXT("nested instance did not run"), LiveEditTest::CountPreConstructRuns(Nested) - NestedRuns, 0);
				TestEqual(TEXT("host did not run"), LiveEditTest::CountPreConstructRuns(LiveHost) - HostRuns, 0);

				LiveEditTest::Compile(HostBlueprint);
				const UUserWidget* Compiled = HostWidget ? HostWidget->GetWidgetObject() : nullptr;
				TestEqual(TEXT("the nested instance draws the exposed value after Compile"),
					LiveEditTest::GetDrawnText(LiveEditTest::FindLive<UUserWidget>(Compiled, TEXT("Nested")), TEXT("Shown")), FString(TEXT("FromHost")));
			}
			LiveSlate.Reset();
			if (UUserWidget* Current = HostWidget ? HostWidget->GetWidgetObject() : nullptr)
			{
				Current->ReleaseSlateResources(true);
			}
		});

		It("runs once through the rebuild of a structural edit, then not for the next template property edit", [this]()
		{
			UWidgetBlueprint* PreConstructBlueprint = LiveEditTest::CreatePreConstructBlueprint(TEXT("PreConstructRebuild"));
			const LiveEditTest::FDrawnInstance Live(PIEWorld.World, PreConstructBlueprint->GeneratedClass);
			int32 Runs = LiveEditTest::CountPreConstructRuns(Live.Widget);

			LiveEditTest::AddNamed(PreConstructBlueprint, UTextBlock::StaticClass(), TEXT("Added"), PreConstructBlueprint->WidgetTree->RootWidget);
			LiveEditTest::SetTemplateText(PreConstructBlueprint, TEXT("Shown"), TEXT("Overwritten"));
			Sync->Flush();
			TestNotNull(TEXT("rebuilt with the added widget"), LiveEditTest::FindLive<UTextBlock>(Live.Widget, TEXT("Added")));
			TestEqual(TEXT("drawn after the rebuild"), LiveEditTest::GetDrawnText(Live.Widget, TEXT("Shown")), FString(TEXT("Default")));
			TestEqual(TEXT("ran PreConstruct once for the rebuild"), LiveEditTest::CountPreConstructRuns(Live.Widget) - Runs, 1);

			Runs = LiveEditTest::CountPreConstructRuns(Live.Widget);
			LiveEditTest::SetTemplateText(PreConstructBlueprint, TEXT("Shown"), TEXT("Again"));
			Sync->Flush();
			TestEqual(TEXT("the property edit waits for Compile"), LiveEditTest::GetLiveText(Live.Widget, TEXT("Shown")), FString(TEXT("Default")));
			TestEqual(TEXT("no run for the property edit"), LiveEditTest::CountPreConstructRuns(Live.Widget) - Runs, 0);
		});

		It("runs nothing more than the engine does while UMG.Editor.LiveEditInPIE is off", [this]()
		{
			UWidgetBlueprint* PreConstructBlueprint = LiveEditTest::CreatePreConstructBlueprint(TEXT("PreConstructOff"));
			const LiveEditTest::FDrawnInstance Live(PIEWorld.World, PreConstructBlueprint->GeneratedClass);
			LiveEditTest::GetLiveEditVariable()->Set(false, ECVF_SetByConsole);
			int32 Runs = LiveEditTest::CountPreConstructRuns(Live.Widget);

			LiveEditTest::SetTemplateText(PreConstructBlueprint, TEXT("Shown"), TEXT("Overwritten"));
			Sync->Flush();
			TestEqual(TEXT("a template edit does not reach the instance"),
				LiveEditTest::GetLiveText(Live.Widget, TEXT("Shown")), FString(TEXT("Default")));
			TestEqual(TEXT("a template edit runs nothing"), LiveEditTest::CountPreConstructRuns(Live.Widget) - Runs, 0);

			// The engine carries a class default edit to inheriting instances, whose PostEditChangeProperty runs PreConstruct.
			Runs = LiveEditTest::CountPreConstructRuns(Live.Widget);
			LiveEditTest::SetCaption(PreConstructBlueprint->GeneratedClass->GetDefaultObject(), TEXT("Edited"));
			Sync->Flush();
			TestEqual(TEXT("the engine's class default propagation is drawn"),
				LiveEditTest::GetDrawnText(Live.Widget, TEXT("Shown")), FString(TEXT("Edited")));
			TestEqual(TEXT("only the engine's run"), LiveEditTest::CountPreConstructRuns(Live.Widget) - Runs, 1);
		});
	});

	Describe("Sessions and edit records", [this]()
	{
		It("follows PIE from OnBegin and OnEnd, not from OnStart, which a session in a new process sends without OnEnd", [this]()
		{
			TestFalse(TEXT("not bound to OnStart"), UE::Editor::PIE::OnStart.IsBoundToObject(Subsystem));
			TestTrue(TEXT("bound to OnBegin"), UE::Editor::PIE::OnBegin.IsBoundToObject(Subsystem));
			TestTrue(TEXT("bound to OnEnd"), UE::Editor::PIE::OnEnd.IsBoundToObject(Subsystem));
		});

		It("brings an instance created after an edit made while no instance ran up to date at the next flush", [this]()
		{
			UWidgetBlueprint* Unseen = LiveEditTest::CreateBlueprint(TEXT("SyncUnseen"));
			LiveEditTest::Compile(Unseen);
			LiveEditTest::AddNamed(Unseen, UTextBlock::StaticClass(), TEXT("Added"), Unseen->WidgetTree->RootWidget);
			Sync->Flush();

			const LiveEditTest::FDrawnInstance Late(PIEWorld.World, Unseen->GeneratedClass.Get());
			TestNull(TEXT("built from the compiled class"), LiveEditTest::FindLive<UTextBlock>(Late.Widget, TEXT("Added")));
			Sync->Flush();
			TestNotNull(TEXT("late instance has the added widget"), LiveEditTest::FindLive<UTextBlock>(Late.Widget, TEXT("Added")));
		});

		It("brings an instance of a parent created after an edit that only a derived instance saw up to date", [this]()
		{
			UWidgetBlueprint* Parent = LiveEditTest::CreateBlueprint(TEXT("SyncSeenParent"));
			LiveEditTest::Compile(Parent);
			UWidgetBlueprint* Derived = LiveEditTest::CreateBlueprint(TEXT("SyncSeenDerived"), Parent->GeneratedClass.Get(), nullptr);
			LiveEditTest::Compile(Derived);
			const LiveEditTest::FDrawnInstance DerivedInstance(PIEWorld.World, Derived->GeneratedClass.Get());
			LiveEditTest::AddNamed(Parent, UTextBlock::StaticClass(), TEXT("Added"), Parent->WidgetTree->RootWidget);
			Sync->Flush();
			TestNotNull(TEXT("fixture: the derived instance is rebuilt"), LiveEditTest::FindLive<UTextBlock>(DerivedInstance.Widget, TEXT("Added")));

			const LiveEditTest::FDrawnInstance Late(PIEWorld.World, Parent->GeneratedClass.Get());
			Sync->Flush();
			TestNotNull(TEXT("late parent instance has the added widget"), LiveEditTest::FindLive<UTextBlock>(Late.Widget, TEXT("Added")));
		});

		It("keeps a derived instance's rebuilt structure through a compile of another blueprint, so removing the parent edit reaches it", [this]()
		{
			UWidgetBlueprint* Parent = LiveEditTest::CreateBlueprint(TEXT("SyncKeptParent"));
			LiveEditTest::Compile(Parent);
			UWidgetBlueprint* Derived = LiveEditTest::CreateBlueprint(TEXT("SyncKeptDerived"), Parent->GeneratedClass.Get(), nullptr);
			LiveEditTest::Compile(Derived);
			const LiveEditTest::FDrawnInstance DerivedInstance(PIEWorld.World, Derived->GeneratedClass.Get());
			UWidget* Added = LiveEditTest::AddNamed(Parent, UTextBlock::StaticClass(), TEXT("Added"), Parent->WidgetTree->RootWidget);
			Sync->Flush();
			TestNotNull(TEXT("fixture: the derived instance is rebuilt"), LiveEditTest::FindLive<UTextBlock>(DerivedInstance.Widget, TEXT("Added")));
			TestTrue(TEXT("fixture: the derived blueprint itself is up to date"), Derived->IsUpToDate());

			LiveEditTest::Compile(LiveEditTest::CreateBlueprint(TEXT("SyncKeptUnrelated")));
			TestFalse(TEXT("fixture: the parent edit is not compiled"), Parent->IsUpToDate());

			FText Error;
			TestTrue(TEXT("remove the added widget"), Added && UWidgetBlueprintEditorSubsystem::RemoveWidget(Parent, Added, Error));
			Sync->Flush();
			TestNull(TEXT("the removal reaches the derived instance"), LiveEditTest::FindLive<UTextBlock>(DerivedInstance.Widget, TEXT("Added")));
		});

		It("rebuilds no further instance once the Construct of a rebuilt instance stops the sync", [this]()
		{
			const LiveEditTest::FDrawnInstance Second(PIEWorld.World, Blueprint->GeneratedClass.Get());
			const UClass* BlueprintClass = Blueprint->GeneratedClass.Get();
			bool bStopped = false;
			// Stands in for Construct code, or a click in the debugger loop of a breakpoint in Construct, that turns the switch off.
			const FDelegateHandle Handle = UE::UMG::FDebugging::OnUserWidgetConstructed.AddLambda(
				[this, BlueprintClass, &bStopped](const UE::UMG::FDebugging::FUserWidgetLifetimeArgs& Args)
				{
					if (!bStopped && Args.UserWidget && Args.UserWidget->GetClass() == BlueprintClass)
					{
						bStopped = true;
						Sync->Stop();
					}
				});
			LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
			Sync->Flush();
			UE::UMG::FDebugging::OnUserWidgetConstructed.Remove(Handle);

			TestTrue(TEXT("a rebuild stopped the sync"), bStopped && !Sync->IsStarted());
			const int32 RebuiltCount = (LiveEditTest::FindLive<UTextBlock>(Instance, TEXT("Added")) ? 1 : 0)
				+ (LiveEditTest::FindLive<UTextBlock>(Second.Widget, TEXT("Added")) ? 1 : 0);
			TestEqual(TEXT("only the instance whose rebuild stopped the sync is rebuilt"), RebuiltCount, 1);
		});
	});
}

// ============================================================================
// Toggle
// ============================================================================

BEGIN_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_Toggle, "UMG.Editor.LiveEdit.Toggle", LiveEditTest::Flags)
	LiveEditTest::FLiveEditSwitch Switch;
	LiveEditTest::FFakePIEWorld PIEWorld;
	UWidgetBlueprintLiveEditSubsystem* Subsystem = nullptr;
	bool bHadSavedChoice = false;
	bool bSavedChoice = false;
	bool bWasPIERunning = false;
END_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_Toggle)

void FWidgetBlueprintLiveEditSpec_Toggle::Define()
{
	BeforeEach([this]()
	{
		Switch.TurnOn();
		bHadSavedChoice = GConfig->GetBool(UE::UMGLiveEdit::ConfigSection, UE::UMGLiveEdit::ConfigKey, bSavedChoice, GEditorPerProjectIni);
		Subsystem = GEditor->GetEditorSubsystem<UWidgetBlueprintLiveEditSubsystem>();
		bWasPIERunning = GEditor->IsPlayingSessionInEditor();
	});

	AfterEach([this]()
	{
		if (bWasPIERunning)
		{
			Subsystem->HandlePIEStarted(false);
		}
		else
		{
			Subsystem->HandlePIEEnded(false);
		}
		PIEWorld.Destroy();

		if (bHadSavedChoice)
		{
			GConfig->SetBool(UE::UMGLiveEdit::ConfigSection, UE::UMGLiveEdit::ConfigKey, bSavedChoice, GEditorPerProjectIni);
		}
		else
		{
			GConfig->RemoveKey(UE::UMGLiveEdit::ConfigSection, UE::UMGLiveEdit::ConfigKey, GEditorPerProjectIni);
		}
		GConfig->Flush(false, GEditorPerProjectIni);
		Switch.Restore();
	});

	It("flips the switch from the designer toolbar entry and saves the choice", [this]()
	{
		UToolMenu* Toolbar = UToolMenus::Get()->FindMenu(TEXT("AssetEditor.WidgetBlueprintEditor.ToolBar.DesignerName"));
		FToolMenuSection* Section = Toolbar ? Toolbar->FindSection(TEXT("UMGLiveEdit")) : nullptr;
		const FToolMenuEntry* Entry = Section ? Section->FindEntry(TEXT("ToggleLiveEditInPIE")) : nullptr;
		TSharedPtr<const FUICommandList> CommandList;
		const FUIAction* Action = Entry ? Entry->GetActionForCommand(FToolMenuContext(), CommandList) : nullptr;
		TestNotNull(TEXT("toolbar entry with an action"), Action);
		if (!Action)
		{
			return;
		}
		TestTrue(TEXT("toggle button"), FUMGLiveEditCommands::Get().ToggleLiveEditInPIE->GetUserInterfaceType() == EUserInterfaceActionType::ToggleButton);

		Action->Execute();
		bool bSaved = true;
		TestFalse(TEXT("switch off"), LiveEditTest::GetLiveEditVariable()->GetBool());
		TestTrue(TEXT("choice saved"), GConfig->GetBool(UE::UMGLiveEdit::ConfigSection, UE::UMGLiveEdit::ConfigKey, bSaved, GEditorPerProjectIni));
		TestFalse(TEXT("saved off"), bSaved);
		TestTrue(TEXT("unchecked"), Action->GetCheckState() == ECheckBoxState::Unchecked);
		TestTrue(TEXT("set as a console change"), LiveEditTest::GetLiveEditVariable()->TestFlags(ECVF_SetByConsole));

		Action->Execute();
		TestTrue(TEXT("switch on"), LiveEditTest::GetLiveEditVariable()->GetBool());
		GConfig->GetBool(UE::UMGLiveEdit::ConfigSection, UE::UMGLiveEdit::ConfigKey, bSaved, GEditorPerProjectIni);
		TestTrue(TEXT("saved on"), bSaved);
		TestTrue(TEXT("checked"), Action->GetCheckState() == ECheckBoxState::Checked);
	});

	It("applies the saved choice at project setting priority, below the console", [this]()
	{
		IConsoleVariable* Variable = LiveEditTest::GetLiveEditVariable();
		const EConsoleVariableFlags SavedFlags = Variable->GetFlags();

		GConfig->SetBool(UE::UMGLiveEdit::ConfigSection, UE::UMGLiveEdit::ConfigKey, false, GEditorPerProjectIni);
		AddExpectedMessage(TEXT("was ignored as it is lower priority"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, false);
		UE::UMGLiveEdit::ApplySavedLiveEditInPIE();
		TestTrue(TEXT("a console value wins over the saved choice"), Variable->GetBool());

		// A fresh session has only the constructor value, which the saved choice overrides.
		Variable->SetFlags(static_cast<EConsoleVariableFlags>((SavedFlags & ~ECVF_SetByMask) | ECVF_SetByConstructor));
		UE::UMGLiveEdit::ApplySavedLiveEditInPIE();
		TestFalse(TEXT("saved choice applied"), Variable->GetBool());
		TestTrue(TEXT("at project setting priority"), Variable->TestFlags(ECVF_SetByProjectSetting));
		Variable->SetFlags(SavedFlags);
	});

	It("binds nothing while the switch is off, even with PIE running", [this]()
	{
		LiveEditTest::GetLiveEditVariable()->Set(false, ECVF_SetByConsole);
		Subsystem->HandlePIEStarted(false);
		TestFalse(TEXT("not listening"), Subsystem->IsListening());
		TestFalse(TEXT("not active"), Subsystem->IsLiveEditActive(LiveEditTest::CreateBlueprint(TEXT("Off"))));
	});

	It("binds and unbinds with PIE and with the switch while it is on", [this]()
	{
		Subsystem->HandlePIEEnded(false);
		TestFalse(TEXT("not listening before PIE"), Subsystem->IsListening());

		Subsystem->HandlePIEStarted(false);
		TestTrue(TEXT("listening in PIE"), Subsystem->IsListening());
		TestTrue(TEXT("active in PIE"), Subsystem->IsLiveEditActive(LiveEditTest::CreateBlueprint(TEXT("On"))));

		LiveEditTest::GetLiveEditVariable()->Set(false, ECVF_SetByConsole);
		TestFalse(TEXT("switch off mid-session unbinds"), Subsystem->IsListening());
		LiveEditTest::GetLiveEditVariable()->Set(true, ECVF_SetByConsole);
		TestTrue(TEXT("switch on mid-session binds"), Subsystem->IsListening());

		Subsystem->HandlePIEEnded(false);
		TestFalse(TEXT("PIE end unbinds"), Subsystem->IsListening());
	});

	It("finds PIE instances of the blueprint and of derived blueprints only", [this]()
	{
		PIEWorld.Create();
		UWidgetBlueprint* Blueprint = LiveEditTest::CreateBlueprint(TEXT("Instances"));
		UWidgetBlueprint* Derived = LiveEditTest::CreateBlueprint(TEXT("Derived"), Blueprint->GeneratedClass.Get());

		UUserWidget* PIEInstance = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		UUserWidget* DerivedInstance = CreateWidget<UUserWidget>(PIEWorld.World, Derived->GeneratedClass.Get());
		FWidgetBlueprintEditorUtils::FCreateWidgetFromBlueprintParams PreviewParams;
		PreviewParams.FlagsToApply = EWidgetDesignFlags::Designing;
		UUserWidget* Preview = FWidgetBlueprintEditorUtils::CreateUserWidgetFromBlueprint(GetTransientPackage(), Blueprint, PreviewParams);
		UUserWidget* Worldless = NewObject<UUserWidget>(GetTransientPackage(), Blueprint->GeneratedClass);

		const TArray<UUserWidget*> LiveInstances = Subsystem->GetLiveInstances(Blueprint);

		TestEqual(TEXT("count"), LiveInstances.Num(), 2);
		TestTrue(TEXT("PIE instance"), LiveInstances.Contains(PIEInstance));
		TestTrue(TEXT("derived PIE instance"), LiveInstances.Contains(DerivedInstance));
		TestFalse(TEXT("no design-time preview"), LiveInstances.Contains(Preview));
		TestFalse(TEXT("no instance outside a PIE world"), LiveInstances.Contains(Worldless));
	});
}

// ============================================================================
// Compile in PIE rebuild
// ============================================================================

BEGIN_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_CompileRebuild, "UMG.Editor.LiveEdit.CompileRebuild", LiveEditTest::Flags)
	LiveEditTest::FLiveEditSwitch Switch;
	LiveEditTest::FFakePIEWorld PIEWorld;
	UWidgetBlueprintLiveEditSubsystem* Subsystem = nullptr;
	bool bWasPIERunning = false;
	UWidgetBlueprint* Blueprint = nullptr;
	UUserWidget* Instance = nullptr;
	TSharedPtr<SObjectWidget> Host;
	TArray<TSharedPtr<SObjectWidget>> ExtraHosts;
	UWidgetBlueprint* Inner = nullptr;
	UWidgetBlueprint* Outer = nullptr;
	TSharedPtr<SObjectWidget> OuterHost;

	/** Creates a user widget whose event OutFunctionName, of the field value changed signature, adds one list entry extension per call. */
	static UUserWidget* CreateFieldListener(UWorld* World, FName& OutFunctionName);

	/** Returns how many times the listener's event ran. */
	static int32 CountListenerCalls(const UUserWidget* Listener);

	/** Records Construct and Destruct of every user widget, in order, through the UMG debugging broadcasts. */
	struct FLifetimeLog
	{
		FLifetimeLog();
		~FLifetimeLog();

		/** Returns the recorded events of Widgets, written as "Construct N" or "Destruct N" with N the index in Widgets. */
		FString Describe(const TArray<FObjectKey>& Widgets) const;

		TArray<TPair<FObjectKey, bool>> Events;
		FDelegateHandle ConstructedHandle;
		FDelegateHandle DestructedHandle;
	};

	/** Returns true when Widget has Slate that sits inside Ancestor's Slate hierarchy. */
	static bool IsDrawnUnder(const UWidget* Widget, const TSharedPtr<SWidget>& Ancestor);

	/** Returns true when the user widget the host routes to draws its current root in that host. */
	static bool HostDrawsRootOf(const TSharedPtr<SObjectWidget>& InHost, const UUserWidget* Widget);

END_DEFINE_SPEC(FWidgetBlueprintLiveEditSpec_CompileRebuild)

UUserWidget* FWidgetBlueprintLiveEditSpec_CompileRebuild::CreateFieldListener(UWorld* World, FName& OutFunctionName)
{
	UWidgetBlueprint* ListenerBlueprint = LiveEditTest::CreateBlueprint(TEXT("Listener"));
	const UFunction* AddDelegateFunction =
		UWidget::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UWidget, K2_AddFieldValueChangedDelegate));
	const FDelegateProperty* DelegateProperty = CastFieldChecked<FDelegateProperty>(AddDelegateFunction->FindPropertyByName(TEXT("Delegate")));
	UEdGraph* EventGraph = FBlueprintEditorUtils::FindEventGraph(ListenerBlueprint);
	OutFunctionName = FName(TEXT("OnFieldValueChanged"));
	UK2Node_CustomEvent* EventNode = UK2Node_CustomEvent::CreateFromFunction(FVector2D::ZeroVector, EventGraph, OutFunctionName.ToString(),
		DelegateProperty->SignatureFunction, false);

	UK2Node_CallFunction* AddNode = LiveEditTest::AddCallNode(ListenerBlueprint,
		UUserWidget::StaticClass()->FindFunctionByName(TEXT("AddExtension")));
	AddNode->FindPinChecked(TEXT("InExtensionType"))->DefaultObject = UListEntryEventExtension::StaticClass();
	EventGraph->GetSchema()->TryCreateConnection(EventNode->FindPinChecked(UEdGraphSchema_K2::PN_Then), AddNode->GetExecPin());
	LiveEditTest::Compile(ListenerBlueprint);
	return CreateWidget<UUserWidget>(World, ListenerBlueprint->GeneratedClass.Get());
}

int32 FWidgetBlueprintLiveEditSpec_CompileRebuild::CountListenerCalls(const UUserWidget* Listener)
{
	return Listener ? Listener->GetExtensions(UListEntryEventExtension::StaticClass()).Num() : 0;
}

FWidgetBlueprintLiveEditSpec_CompileRebuild::FLifetimeLog::FLifetimeLog()
{
	ConstructedHandle = UE::UMG::FDebugging::OnUserWidgetConstructed.AddLambda([this](const UE::UMG::FDebugging::FUserWidgetLifetimeArgs& Args)
	{
		Events.Emplace(FObjectKey(Args.UserWidget), true);
	});
	DestructedHandle = UE::UMG::FDebugging::OnUserWidgetDestructed.AddLambda([this](const UE::UMG::FDebugging::FUserWidgetLifetimeArgs& Args)
	{
		Events.Emplace(FObjectKey(Args.UserWidget), false);
	});
}

FWidgetBlueprintLiveEditSpec_CompileRebuild::FLifetimeLog::~FLifetimeLog()
{
	UE::UMG::FDebugging::OnUserWidgetConstructed.Remove(ConstructedHandle);
	UE::UMG::FDebugging::OnUserWidgetDestructed.Remove(DestructedHandle);
}

FString FWidgetBlueprintLiveEditSpec_CompileRebuild::FLifetimeLog::Describe(const TArray<FObjectKey>& Widgets) const
{
	TArray<FString> Parts;
	for (const TPair<FObjectKey, bool>& Event : Events)
	{
		const int32 Index = Widgets.Find(Event.Key);
		if (Index != INDEX_NONE)
		{
			Parts.Add(FString::Printf(TEXT("%s %d"), Event.Value ? TEXT("Construct") : TEXT("Destruct"), Index));
		}
	}
	return FString::Join(Parts, TEXT(", "));
}

bool FWidgetBlueprintLiveEditSpec_CompileRebuild::IsDrawnUnder(const UWidget* Widget, const TSharedPtr<SWidget>& Ancestor)
{
	TSharedPtr<SWidget> SlateWidget = Widget ? Widget->GetCachedWidget() : TSharedPtr<SWidget>();
	while (SlateWidget && SlateWidget != Ancestor)
	{
		SlateWidget = SlateWidget->GetParentWidget();
	}
	return SlateWidget.IsValid();
}

bool FWidgetBlueprintLiveEditSpec_CompileRebuild::HostDrawsRootOf(const TSharedPtr<SObjectWidget>& InHost, const UUserWidget* Widget)
{
	const UWidget* Root = Widget ? Widget->GetRootWidget() : nullptr;
	return InHost && InHost->GetWidgetObject() == Widget && Root && Root->GetCachedWidget()
		&& LiveEditTest::GetHostedContent(InHost) == Root->GetCachedWidget();
}

void FWidgetBlueprintLiveEditSpec_CompileRebuild::Define()
{
	BeforeEach([this]()
	{
		Switch.TurnOn();
		Subsystem = GEditor->GetEditorSubsystem<UWidgetBlueprintLiveEditSubsystem>();
		bWasPIERunning = GEditor->IsPlayingSessionInEditor();
		Subsystem->HandlePIEStarted(false);
		PIEWorld.Create();

		Blueprint = LiveEditTest::CreateBlueprint(TEXT("Compile"));
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Label"), Blueprint->WidgetTree->RootWidget)->bIsVariable = true;
		LiveEditTest::Compile(Blueprint);

		Instance = CreateWidget<UUserWidget>(PIEWorld.World, Blueprint->GeneratedClass.Get());
		const TSharedRef<SWidget> TakenWidget = Instance->TakeWidget();
		Host = LiveEditTest::GetHost(Instance);
	});

	AfterEach([this]()
	{
		ExtraHosts.Add(Host);
		for (const TSharedPtr<SObjectWidget>& ReleasedHost : ExtraHosts)
		{
			if (UUserWidget* Live = ReleasedHost ? ReleasedHost->GetWidgetObject() : nullptr)
			{
				UGameViewportSubsystem::Get()->RemoveWidget(Live);
				Live->ReleaseSlateResources(true);
			}
		}
		ExtraHosts.Reset();
		Host.Reset();
		Instance = nullptr;
		Blueprint = nullptr;

		if (bWasPIERunning)
		{
			Subsystem->HandlePIEStarted(false);
		}
		else
		{
			Subsystem->HandlePIEEnded(false);
		}
		PIEWorld.Destroy();
		Switch.Restore();
	});

	It("replaces the live widget with a new object that the same outer SObjectWidget draws", [this]()
	{
		const FString Path = Instance->GetPathName();
		LiveEditTest::FLifetimeCounter OldCounter(Instance);
		LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
		// The compile collects the replaced widget after reinstancing, so its Slate is read when reinstancing ends.
		bool bOldHasSlate = true;
		const FDelegateHandle ReinstancedHandle = GEditor->OnBlueprintReinstanced().AddLambda([this, &bOldHasSlate]()
		{
			bOldHasSlate = Instance->GetCachedWidget().IsValid();
		});

		LiveEditTest::Compile(Blueprint);

		GEditor->OnBlueprintReinstanced().Remove(ReinstancedHandle);
		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("a new object"), Live && Live != Instance);
		if (!Live)
		{
			return;
		}
		TestEqual(TEXT("same path"), Live->GetPathName(), Path);
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Live) == Host);
		TestTrue(TEXT("host draws the new root"), HostDrawsRootOf(Host, Live));
		TestTrue(TEXT("tree owned by the new object"), Live->WidgetTree && Live->WidgetTree->GetOuter() == Live);
		TestTrue(TEXT("tree matches the compiled class"), IsDrawnUnder(LiveEditTest::FindLive<UWidget>(Live, TEXT("Added")), Host));
		const UObject* Label = LiveEditTest::GetVariable(Live, TEXT("Label"));
		TestTrue(TEXT("variable points into the new tree"), Label && Label == LiveEditTest::FindLive<UWidget>(Live, TEXT("Label")));
		TestTrue(TEXT("Slot stays null for a top-level widget"), Live->Slot == nullptr);
		TestFalse(TEXT("old object has no Slate"), bOldHasSlate);
		TestEqual(TEXT("old object destructed"), OldCounter.Destructs, 1);
	});

	It("keeps the player context and the viewport slot", [this]()
	{
		UGameViewportSubsystem* ViewportSubsystem = UGameViewportSubsystem::Get();
		FGameViewportWidgetSlot ViewportSlot;
		ViewportSlot.ZOrder = 7;
		ViewportSubsystem->SetWidgetSlot(Instance, ViewportSlot);
		// The compile collects garbage, and a player context holds its player weakly.
		const TStrongObjectPtr<ULocalPlayer> Player(NewObject<ULocalPlayer>(GEngine));
		Instance->SetPlayerContext(FLocalPlayerContext(Player.Get(), PIEWorld.World));

		LiveEditTest::Compile(Blueprint);

		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("a new object"), Live && Live != Instance);
		if (!Live)
		{
			return;
		}
		TestTrue(TEXT("player context kept"), Live->GetPlayerContext().GetLocalPlayer() == Player.Get() && Live->GetPlayerContext().GetWorld() == PIEWorld.World);
		TestEqual(TEXT("viewport slot kept"), ViewportSubsystem->GetWidgetSlot(Live).ZOrder, 7);
		TestTrue(TEXT("host draws the new root"), HostDrawsRootOf(Host, Live));
	});

	It("carries an extension added at runtime to the rebuilt widget as the same object, with its delegates bound", [this]()
	{
		UListEntryEventExtension* Extension = Instance->AddExtension<UListEntryEventExtension>();
		const TWeakObjectPtr<UListEntryEventExtension> WeakExtension(Extension);
		int32 Releases = 0;
		Extension->OnEntryReleased().AddLambda([&Releases]()
		{
			++Releases;
		});
		const FObjectKey InstanceKey(Instance);
		const FLifetimeLog Lifetime;

		LiveEditTest::Compile(Blueprint);
		UUserWidget* FirstLive = Host->GetWidgetObject();
		const FObjectKey FirstLiveKey(FirstLive);
		LiveEditTest::Compile(Blueprint);
		UUserWidget* Live = Host->GetWidgetObject();

		TestTrue(TEXT("a new object after each compile"), FirstLiveKey != InstanceKey && Live && FObjectKey(Live) != FirstLiveKey);
		if (!Live)
		{
			return;
		}
		UListEntryEventExtension* LiveExtension = Live->GetExtension<UListEntryEventExtension>();
		TestTrue(TEXT("same extension object on the rebuilt widget"), WeakExtension.IsValid() && LiveExtension == WeakExtension.Get());
		TestTrue(TEXT("extension outered to the rebuilt widget"), LiveExtension && LiveExtension->GetOuter() == Live);
		TestEqual(TEXT("one extension of its class"), Live->GetExtensions(UListEntryEventExtension::StaticClass()).Num(), 1);
		if (LiveExtension)
		{
			LiveExtension->OnEntryReleased().Broadcast();
		}
		TestEqual(TEXT("delegate bound before the compiles fires"), Releases, 1);
		// Extensions construct and destruct with their widget, so each Construct follows the Destruct of the widget it left.
		TestEqual(TEXT("Destruct and Construct paired"), Lifetime.Describe({ InstanceKey, FirstLiveKey, FObjectKey(Live) }),
			FString(TEXT("Destruct 0, Construct 1, Destruct 1, Construct 2")));
		TestTrue(TEXT("host draws the new root"), HostDrawsRootOf(Host, Live));
	});

	It("creates an extension the class adds on initialization anew rather than carrying it", [this]()
	{
		UK2Node_CallFunction* AddNode = LiveEditTest::AddEventCall(Blueprint, GET_FUNCTION_NAME_CHECKED(UUserWidget, OnInitialized),
			UUserWidget::StaticClass()->FindFunctionByName(TEXT("AddExtension")));
		AddNode->FindPinChecked(TEXT("InExtensionType"))->DefaultObject = UListEntryEventExtension::StaticClass();
		LiveEditTest::Compile(Blueprint);
		UUserWidget* Created = Host->GetWidgetObject();
		UListEntryEventExtension* Extension = Created ? Created->GetExtension<UListEntryEventExtension>() : nullptr;
		TestNotNull(TEXT("fixture: the class adds the extension"), Extension);
		const TWeakObjectPtr<UListEntryEventExtension> WeakExtension(Extension);

		LiveEditTest::Compile(Blueprint);

		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("a new object"), Live && Live != Created);
		if (!Live)
		{
			return;
		}
		UListEntryEventExtension* LiveExtension = Live->GetExtension<UListEntryEventExtension>();
		TestTrue(TEXT("a new extension from the new class"), LiveExtension && LiveExtension != WeakExtension.Get(true));
		TestTrue(TEXT("extension outered to the rebuilt widget"), LiveExtension && LiveExtension->GetOuter() == Live);
		TestEqual(TEXT("the old extension not carried next to it"), Live->GetExtensions(UListEntryEventExtension::StaticClass()).Num(), 1);
		TestTrue(TEXT("host draws the new root"), HostDrawsRootOf(Host, Live));
	});

	It("runs Event Construct logic added before the compile on the rebuilt widget", [this]()
	{
		UK2Node_CallFunction* CallNode = LiveEditTest::AddEventCall(Blueprint, GET_FUNCTION_NAME_CHECKED(UUserWidget, Construct),
			UWidget::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UWidget, SetRenderOpacity)));
		CallNode->FindPinChecked(TEXT("InOpacity"))->DefaultValue = TEXT("0.25");
		TestEqual(TEXT("opacity before the compile"), Instance->GetRenderOpacity(), 1.0f);

		LiveEditTest::Compile(Blueprint);

		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("compiled"), Blueprint->Status == BS_UpToDate);
		TestTrue(TEXT("a new object"), Live && Live != Instance);
		TestEqual(TEXT("Construct ran the new logic"), Live ? Live->GetRenderOpacity() : -1.0f, 0.25f);
	});

	It("keeps the old widget drawn when the compile fails", [this]()
	{
		// A TextBlock call with no target fails to compile in a user widget blueprint.
		LiveEditTest::AddEventCall(Blueprint, GET_FUNCTION_NAME_CHECKED(UUserWidget, Construct),
			UTextBlock::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UTextBlock, SetText)));
		AddExpectedMessage(TEXT("must have a connection"), EAutomationExpectedMessageFlags::Contains, 0);

		LiveEditTest::Compile(Blueprint);

		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("compile failed"), Blueprint->Status == BS_Error);
		TestTrue(TEXT("host routes to a valid widget"), IsValid(Live));
		TestTrue(TEXT("host draws its root"), HostDrawsRootOf(Host, Live));
		TestTrue(TEXT("its label is drawn"), IsDrawnUnder(LiveEditTest::FindLive<UWidget>(Live, TEXT("Label")), Host));
	});

	It("leaves the widget to vanish as before while the switch is off", [this]()
	{
		LiveEditTest::GetLiveEditVariable()->Set(false, ECVF_SetByConsole);
		const FString Path = Instance->GetPathName();

		LiveEditTest::Compile(Blueprint);

		const UUserWidget* Live = FindObject<UUserWidget>(nullptr, *Path);
		TestTrue(TEXT("a new object at the path"), Live && Live != Instance);
		TestFalse(TEXT("new object not rebuilt"), Live && Live->GetCachedWidget().IsValid());
		TestTrue(TEXT("host shows nothing"), LiveEditTest::GetHostedContent(Host) == SNullWidget::NullWidget);
	});

	It("keeps the row, item, owning list and selection of a list entry a compile replaced, and moves its cached Slate in the entry pools", [this]()
	{
		UWidgetBlueprint* EntryBlueprint = LiveEditTest::CreateBlueprint(TEXT("ListEntry"));
		FBlueprintEditorUtils::ImplementNewInterface(EntryBlueprint, UUserObjectListEntry::StaticClass()->GetClassPathName());
		LiveEditTest::Compile(EntryBlueprint);
		UPanelWidget* Root = Cast<UPanelWidget>(Instance->GetRootWidget());
		UListView* List = Instance->WidgetTree->ConstructWidget<UListView>(UListView::StaticClass(), TEXT("List"));
		UDynamicEntryBox* EntryBox = Instance->WidgetTree->ConstructWidget<UDynamicEntryBox>(UDynamicEntryBox::StaticClass(), TEXT("EntryBox"));
		FindFProperty<FClassProperty>(UListViewBase::StaticClass(), TEXT("EntryWidgetClass"))
			->SetObjectPropertyValue_InContainer(List, EntryBlueprint->GeneratedClass);
		const TArray<UObject*> Items = { NewObject<UTextBlock>(GetTransientPackage()), NewObject<UTextBlock>(GetTransientPackage()) };
		List->SetListItems(Items);
		Root->AddChild(List);
		List->SetSelectedItem(Items[0]);
		Root->AddChild(EntryBox);
		UUserWidget* BoxEntry = EntryBox->CreateEntry<UUserWidget>(TSubclassOf<UUserWidget>(EntryBlueprint->GeneratedClass.Get()));

		// Painting ticks the list view, which generates its rows.
		const FVector2f WindowSize(400.0f, 400.0f);
		const TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(WindowSize);
		Window->SetContent(Host.ToSharedRef());
		Window->SlatePrepass(1.0f);
		FHittestGrid HittestGrid;
		const FGeometry RootGeometry = FGeometry::MakeRoot(WindowSize, FSlateLayoutTransform());
		FSlateWindowElementList ElementList(Window);
		Host->Paint(FPaintArgs(nullptr, HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f), RootGeometry, RootGeometry.GetLayoutBoundingRect(),
			ElementList, 0, FWidgetStyle(), true);
		if (const TSharedPtr<SWidget> ListWidget = List->GetCachedWidget())
		{
			ListWidget->Tick(ListWidget->GetCachedGeometry(), 0.0, 0.0f);
		}

		const TArray<UUserWidget*> Entries = List->GetDisplayedEntryWidgets();
		UUserWidget* const OldEntry = Entries.Num() > 0 ? Entries[0] : nullptr;
		const TSharedPtr<const IObjectTableRow> Row = OldEntry ? IObjectTableRow::ObjectRowFromUserWidget(OldEntry) : nullptr;
		TestTrue(TEXT("fixture: a row for the first item"), Row.IsValid());
		TestTrue(TEXT("fixture: the row is selected"), OldEntry && UUserListEntryLibrary::IsListItemSelected(OldEntry));
		TestTrue(TEXT("fixture: the row shows the first item"), OldEntry && UUserObjectListEntryLibrary::GetListItemObject(OldEntry) == Items[0]);
		TestTrue(TEXT("fixture: an entry box entry with Slate"), BoxEntry && BoxEntry->GetCachedWidget().IsValid());
		if (!Row || !BoxEntry)
		{
			return;
		}
		const FLiveEditTestCachedSlateMap& ListCache = (List->*GLiveEditTestListEntryPool).*GLiveEditTestCachedSlate;
		const FLiveEditTestCachedSlateMap& BoxCache = (EntryBox->*GLiveEditTestBoxEntryPool).*GLiveEditTestCachedSlate;
		const TSharedPtr<SWidget> BoxEntrySlate = BoxEntry->GetCachedWidget();
		// The compile collects the replaced entries, so their keys are taken first.
		const TObjectKey<UUserWidget> OldEntryKey(OldEntry);
		const TObjectKey<UUserWidget> OldBoxEntryKey(BoxEntry);

		LiveEditTest::Compile(EntryBlueprint);

		UUserWidget* NewEntry = Row->GetUserWidget();
		TestTrue(TEXT("the row hosts a new entry of the compiled class"),
			NewEntry && NewEntry != OldEntry && NewEntry->GetClass() == EntryBlueprint->GeneratedClass);
		TestTrue(TEXT("the row is found from the new entry"), IObjectTableRow::ObjectRowFromUserWidget(NewEntry) == Row);
		TestTrue(TEXT("the new entry's owning list view"), UUserListEntryLibrary::GetOwningListView(NewEntry) == List);
		TestTrue(TEXT("the new entry's item"), UUserObjectListEntryLibrary::GetListItemObject(NewEntry) == Items[0]);
		TestTrue(TEXT("the new entry is selected"), UUserListEntryLibrary::IsListItemSelected(NewEntry));
		const FLiveEditTestCachedSlateMap::ValueType* ListSlate = ListCache.Find(NewEntry);
		TestTrue(TEXT("the list pool caches the row for the new entry"), ListSlate && *ListSlate == NewEntry->GetCachedWidget());
		TestFalse(TEXT("the list pool keeps no key for the replaced entry"), ListCache.Contains(OldEntryKey));

		UUserWidget* NewBoxEntry = EntryBox->GetAllEntries().Num() == 1 ? EntryBox->GetAllEntries()[0] : nullptr;
		TestTrue(TEXT("the entry box holds a new entry"), NewBoxEntry && NewBoxEntry != BoxEntry && NewBoxEntry->GetCachedWidget() == BoxEntrySlate);
		const FLiveEditTestCachedSlateMap::ValueType* BoxSlate = NewBoxEntry ? BoxCache.Find(NewBoxEntry) : nullptr;
		TestTrue(TEXT("the entry box pool caches the host for the new entry"), BoxSlate && *BoxSlate == BoxEntrySlate);
		TestFalse(TEXT("the entry box pool keeps no key for the replaced entry"), BoxCache.Contains(OldBoxEntryKey));

		Root->RemoveChild(List);
		Root->RemoveChild(EntryBox);
	});

	It("draws a property binding added to the blueprint after Compile in PIE", [this]()
	{
		const FName VariableName(TEXT("BoundText"));
		FEdGraphPinType TextType;
		TextType.PinCategory = UEdGraphSchema_K2::PC_Text;
		FBlueprintEditorUtils::AddMemberVariable(Blueprint, VariableName, TextType);
		FProperty* SourceProperty = FindFProperty<FProperty>(Blueprint->SkeletonGeneratedClass, VariableName);
		TestNotNull(TEXT("fixture: the skeleton class has the variable"), SourceProperty);
		if (!SourceProperty)
		{
			return;
		}

		// As the details panel's Bind menu does for a member variable: Label's Text reads BoundText.
		FDelegateEditorBinding Binding;
		Binding.ObjectName = TEXT("Label");
		Binding.PropertyName = TEXT("Text");
		Binding.SourceProperty = VariableName;
		Binding.SourcePath = FEditorPropertyPath({ FFieldVariant(SourceProperty) });
		UBlueprint::GetGuidFromClassByFieldName<FProperty>(Blueprint->SkeletonGeneratedClass, VariableName, Binding.MemberGuid);
		Binding.Kind = EBindingKind::Property;
		Blueprint->Bindings.Add(Binding);
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
		LiveEditTest::Compile(Blueprint);

		UUserWidget* Live = Host->GetWidgetObject();
		TestTrue(TEXT("a new object"), Live && Live != Instance);
		const FTextProperty* BoundProperty = Live ? FindFProperty<FTextProperty>(Live->GetClass(), VariableName) : nullptr;
		TestNotNull(TEXT("the compiled class has the variable"), BoundProperty);
		if (!BoundProperty)
		{
			return;
		}
		BoundProperty->SetPropertyValue_InContainer(Live, INVTEXT("Bound"));
		TestEqual(TEXT("the live Label draws the bound variable"), LiveEditTest::GetDrawnText(Live, TEXT("Label")), FString(TEXT("Bound")));
		TestTrue(TEXT("same outer SObjectWidget"), LiveEditTest::GetHost(Live) == Host);
	});

	Describe("field value changed delegates", [this]()
	{
		It("fires a native and a dynamic delegate another object bound on the live widget once per broadcast after each of two compiles", [this]()
		{
			const UE::FieldNotification::FFieldId FieldId = UWidget::FFieldNotificationClassDescriptor::ToolTipText;
			FName ListenerFunction;
			const TStrongObjectPtr<UUserWidget> Listener(CreateFieldListener(PIEWorld.World, ListenerFunction));
			int32 NativeCalls = 0;
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Listener.Get(),
				[&NativeCalls](UObject*, UE::FieldNotification::FFieldId)
				{
					++NativeCalls;
				}));
			FFieldValueChangedDynamicDelegate DynamicDelegate;
			DynamicDelegate.BindUFunction(Listener.Get(), ListenerFunction);
			Instance->K2_AddFieldValueChangedDelegate(FFieldNotificationId(FieldId.GetName()), DynamicDelegate);
			Instance->BroadcastFieldValueChanged(FieldId);
			TestEqual(TEXT("fixture: native calls before the compile"), NativeCalls, 1);
			TestEqual(TEXT("fixture: dynamic calls before the compile"), CountListenerCalls(Listener.Get()), 1);

			for (int32 CompileIndex = 1; CompileIndex <= 2; ++CompileIndex)
			{
				const UUserWidget* Replaced = Host->GetWidgetObject();
				LiveEditTest::Compile(Blueprint);
				UUserWidget* Live = Host->GetWidgetObject();
				if (!TestTrue(FString::Printf(TEXT("a new object after compile %d"), CompileIndex), Live && Live != Replaced))
				{
					return;
				}

				for (int32 BroadcastIndex = 1; BroadcastIndex <= 2; ++BroadcastIndex)
				{
					const int32 NativeBefore = NativeCalls;
					const int32 DynamicBefore = CountListenerCalls(Listener.Get());
					Live->BroadcastFieldValueChanged(FieldId);
					TestEqual(FString::Printf(TEXT("native calls for broadcast %d after compile %d"), BroadcastIndex, CompileIndex),
						NativeCalls - NativeBefore, 1);
					TestEqual(FString::Printf(TEXT("dynamic calls for broadcast %d after compile %d"), BroadcastIndex, CompileIndex),
						CountListenerCalls(Listener.Get()) - DynamicBefore, 1);
				}
			}
		});

		It("enables the moved field on the rebuilt widget and leaves none enabled on the replaced widget", [this]()
		{
			const UE::FieldNotification::FFieldId FieldId = UWidget::FFieldNotificationClassDescriptor::ToolTipText;
			const TStrongObjectPtr<UObject> Outside(NewObject<UTextBlock>(GetTransientPackage()));
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Outside.Get(),
				[](UObject*, UE::FieldNotification::FFieldId)
				{
				}));
			// The compile collects the replaced widget after reinstancing, so its fields are read when reinstancing ends.
			TBitArray<> ReplacedFields(true, 1);
			const FDelegateHandle ReinstancedHandle = GEditor->OnBlueprintReinstanced().AddLambda([this, &ReplacedFields]()
			{
				ReplacedFields = Instance->*GLiveEditTestEnabledFieldNotifications;
			});

			LiveEditTest::Compile(Blueprint);

			GEditor->OnBlueprintReinstanced().Remove(ReinstancedHandle);
			const UUserWidget* Live = Host->GetWidgetObject();
			TestTrue(TEXT("a new object"), Live && Live != Instance);
			const TBitArray<>* LiveFields = Live ? &(Live->*GLiveEditTestEnabledFieldNotifications) : nullptr;
			TestTrue(TEXT("field enabled on the rebuilt widget"),
				LiveFields && LiveFields->IsValidIndex(FieldId.GetIndex()) && (*LiveFields)[FieldId.GetIndex()]);
			TestEqual(TEXT("no field enabled on the replaced widget"), ReplacedFields.Find(true), INDEX_NONE);
		});

		It("fires and removes a delegate on a blueprint field after a compile adds a field before it", [this]()
		{
			FEdGraphPinType BoolType;
			BoolType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
			FBlueprintEditorUtils::AddMemberVariable(Blueprint, TEXT("Bound"), BoolType);
			FBlueprintEditorUtils::SetBlueprintVariableMetaData(Blueprint, TEXT("Bound"), nullptr, FBlueprintMetadata::MD_FieldNotify, TEXT(""));
			LiveEditTest::Compile(Blueprint);
			UUserWidget* Bound = Host->GetWidgetObject();
			const UE::FieldNotification::FFieldId OldFieldId = Bound->GetFieldNotificationDescriptor().GetField(Bound->GetClass(), TEXT("Bound"));
			const TStrongObjectPtr<UObject> Outside(NewObject<UTextBlock>(GetTransientPackage()));
			int32 OutsideCalls = 0;
			const FDelegateHandle Handle = Bound->AddFieldValueChangedDelegate(OldFieldId,
				INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Outside.Get(),
					[&OutsideCalls](UObject*, UE::FieldNotification::FFieldId)
					{
						++OutsideCalls;
					}));

			// The compiler adds variables in reverse order, so the field of the variable added last takes the first index.
			FBlueprintEditorUtils::AddMemberVariable(Blueprint, TEXT("Earlier"), BoolType);
			FBlueprintEditorUtils::SetBlueprintVariableMetaData(Blueprint, TEXT("Earlier"), nullptr, FBlueprintMetadata::MD_FieldNotify, TEXT(""));
			LiveEditTest::Compile(Blueprint);

			UUserWidget* Live = Host->GetWidgetObject();
			if (!TestNotNull(TEXT("an object behind the host"), Live) || !TestTrue(TEXT("a new object"), Live != Bound))
			{
				return;
			}
			const UE::FieldNotification::FFieldId NewFieldId = Live->GetFieldNotificationDescriptor().GetField(Live->GetClass(), TEXT("Bound"));
			TestNotEqual(TEXT("fixture: the compile moved the field index"), NewFieldId.GetIndex(), OldFieldId.GetIndex());
			Live->BroadcastFieldValueChanged(NewFieldId);
			TestEqual(TEXT("fires for the field at its new index"), OutsideCalls, 1);
			TestTrue(TEXT("removed through the field at its new index"), Live->RemoveFieldValueChangedDelegate(NewFieldId, Handle));
			Live->BroadcastFieldValueChanged(NewFieldId);
			TestEqual(TEXT("no call after the removal"), OutsideCalls, 1);
		});

		It("does not move a delegate bound by an object inside the replaced widget through a compile", [this]()
		{
			const UE::FieldNotification::FFieldId FieldId = UWidget::FFieldNotificationClassDescriptor::ToolTipText;
			const TStrongObjectPtr<UObject> Outside(NewObject<UTextBlock>(GetTransientPackage()));
			UTextBlock* Inside = NewObject<UTextBlock>(Instance);
			int32 InsideCalls = 0;
			int32 OutsideCalls = 0;
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Inside,
				[&InsideCalls](UObject*, UE::FieldNotification::FFieldId)
				{
					++InsideCalls;
				}));
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Outside.Get(),
				[&OutsideCalls](UObject*, UE::FieldNotification::FFieldId)
				{
					++OutsideCalls;
				}));

			LiveEditTest::Compile(Blueprint);

			UUserWidget* Live = Host->GetWidgetObject();
			if (!TestNotNull(TEXT("an object behind the host"), Live) || !TestTrue(TEXT("a new object"), Live != Instance))
			{
				return;
			}
			Live->BroadcastFieldValueChanged(FieldId);
			TestEqual(TEXT("delegate of an outside object moved"), OutsideCalls, 1);
			TestEqual(TEXT("delegate of an object inside the replaced widget not moved"), InsideCalls, 0);
		});

		It("does not move a delegate bound by a live object inside the replaced widget", [this]()
		{
			const UE::FieldNotification::FFieldId FieldId = UWidget::FFieldNotificationClassDescriptor::ToolTipText;
			const TStrongObjectPtr<UObject> Outside(NewObject<UTextBlock>(GetTransientPackage()));
			// A compile marks every object inside the replaced widget as garbage first; a direct replacement keeps them live.
			const TStrongObjectPtr<UObject> Inside(NewObject<UTextBlock>(Instance));
			int32 InsideCalls = 0;
			int32 OutsideCalls = 0;
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Inside.Get(),
				[&InsideCalls](UObject*, UE::FieldNotification::FFieldId)
				{
					++InsideCalls;
				}));
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Outside.Get(),
				[&OutsideCalls](UObject*, UE::FieldNotification::FFieldId)
				{
					++OutsideCalls;
				}));
			UUserWidget* Replacement = NewObject<UUserWidget>(Instance->GetOuter(), Blueprint->GeneratedClass);

			Replacement->ReinitializeFromReplacedWidget(*Instance);

			Replacement->BroadcastFieldValueChanged(FieldId);
			TestTrue(TEXT("host routes to the replacement"), Host->GetWidgetObject() == Replacement);
			TestEqual(TEXT("delegate of an outside object moved"), OutsideCalls, 1);
			TestEqual(TEXT("delegate of a live object inside the replaced widget not moved"), InsideCalls, 0);
		});

		It("leaves the delegates on the replaced widget as before while the switch is off", [this]()
		{
			LiveEditTest::GetLiveEditVariable()->Set(false, ECVF_SetByConsole);
			const UE::FieldNotification::FFieldId FieldId = UWidget::FFieldNotificationClassDescriptor::ToolTipText;
			const TStrongObjectPtr<UObject> Outside(NewObject<UTextBlock>(GetTransientPackage()));
			int32 OutsideCalls = 0;
			Instance->AddFieldValueChangedDelegate(FieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Outside.Get(),
				[&OutsideCalls](UObject*, UE::FieldNotification::FFieldId)
				{
					++OutsideCalls;
				}));
			const FString Path = Instance->GetPathName();

			LiveEditTest::Compile(Blueprint);

			UUserWidget* Live = FindObject<UUserWidget>(nullptr, *Path);
			if (!TestNotNull(TEXT("an object at the path"), Live) || !TestTrue(TEXT("a new object at the path"), Live != Instance))
			{
				return;
			}
			Live->BroadcastFieldValueChanged(FieldId);
			TestFalse(TEXT("new object not rebuilt"), Live->GetCachedWidget().IsValid());
			TestEqual(TEXT("delegate does not fire on the new object"), OutsideCalls, 0);
		});
	});

	Describe("state a rebuild keeps until Compile", [this]()
	{
		It("binds each animation event of the class once after a structural rebuild", [this]()
		{
			UWidgetBlueprint* Animated = LiveEditTest::CreateBlueprint(TEXT("AnimationEvent"));
			LiveEditTest::AddAnimation(Animated, TEXT("Fade"));
			LiveEditTest::Compile(Animated);
			UWidgetBlueprintGeneratedClass* AnimatedClass = Cast<UWidgetBlueprintGeneratedClass>(Animated->GeneratedClass);
			if (!TestNotNull(TEXT("fixture: compiled class"), AnimatedClass))
			{
				return;
			}
			// An Animation Finished event node compiles to this binding object.
			UWidgetAnimationDelegateBinding* EventBinding = NewObject<UWidgetAnimationDelegateBinding>(AnimatedClass);
			FBlueprintWidgetAnimationDelegateBinding& FinishedEvent = EventBinding->WidgetAnimationDelegateBindings.AddDefaulted_GetRef();
			FinishedEvent.Action = EWidgetAnimationEvent::Finished;
			FinishedEvent.AnimationToBind = TEXT("Fade");
			FinishedEvent.FunctionNameToBind = TEXT("Construct");
			AnimatedClass->DynamicBindingObjects.Add(EventBinding);
			UUserWidget* Live = CreateWidget<UUserWidget>(PIEWorld.World, AnimatedClass);
			const TSharedRef<SWidget> TakenWidget = Live->TakeWidget();
			ExtraHosts.Add(LiveEditTest::GetHost(Live));
			const TArray<FAnimationEventBinding>& Callbacks = Live->*GLiveEditTestAnimationCallbacks;
			TestEqual(TEXT("fixture: Initialize binds the event once"), Callbacks.Num(), 1);
			LiveEditTest::AddNamed(Animated, UTextBlock::StaticClass(), TEXT("Added"), Animated->WidgetTree->RootWidget);

			TestTrue(TEXT("rebuilt"), LiveEditTest::Rebuild(Live, Animated));

			TestEqual(TEXT("bound once after the rebuild"), Callbacks.Num(), 1);
			TestTrue(TEXT("bound to the animation the variable plays"),
				Callbacks.Num() == 1 && Callbacks[0].Animation.Get() == LiveEditTest::GetVariable(Live, TEXT("Fade")));
		});

		It("keeps an animation variable on the compiled animation through a structural rebuild when the class holds an editor copy", [this]()
		{
			UWidgetBlueprint* Animated = LiveEditTest::CreateBlueprint(TEXT("AnimationCopy"));
			UWidgetAnimation* Animation = LiveEditTest::AddAnimation(Animated, TEXT("Fade"));
			LiveEditTest::Compile(Animated);
			UWidgetBlueprintGeneratedClass* AnimatedClass = Cast<UWidgetBlueprintGeneratedClass>(Animated->GeneratedClass);
			if (!TestNotNull(TEXT("fixture: compiled class"), AnimatedClass)
				|| !TestTrue(TEXT("fixture: compiled class with one animation"), AnimatedClass->Animations.Num() == 1))
			{
				return;
			}
			UUserWidget* Live = CreateWidget<UUserWidget>(PIEWorld.World, AnimatedClass);
			const TSharedRef<SWidget> TakenWidget = Live->TakeWidget();
			ExtraHosts.Add(LiveEditTest::GetHost(Live));
			const UObject* Compiled = LiveEditTest::GetVariable(Live, TEXT("Fade"));
			TestTrue(TEXT("fixture: the variable plays the compiled animation"), Compiled && Compiled == AnimatedClass->Animations[0].Get());
			// The widget blueprint editor replaces the class's copies whenever the sequencer edits an animation.
			AnimatedClass->Animations = { DuplicateObject<UWidgetAnimation>(Animation, AnimatedClass) };
			LiveEditTest::AddNamed(Animated, UTextBlock::StaticClass(), TEXT("Added"), Animated->WidgetTree->RootWidget);

			TestTrue(TEXT("rebuilt"), LiveEditTest::Rebuild(Live, Animated));

			TestNotNull(TEXT("tree rebuilt"), LiveEditTest::FindLive<UWidget>(Live, TEXT("Added")));
			TestTrue(TEXT("the variable keeps the compiled animation"), LiveEditTest::GetVariable(Live, TEXT("Fade")) == Compiled);
		});

		It("refuses a structural rebuild of a widget with UI components and leaves its tree", [this]()
		{
			Instance->AddExtension<UUIComponentUserWidgetExtension>();
			const UWidgetTree* LiveTree = Instance->WidgetTree;
			LiveEditTest::AddNamed(Blueprint, UTextBlock::StaticClass(), TEXT("Added"), Blueprint->WidgetTree->RootWidget);
			LiveEditTest::FLifetimeCounter Counter(Instance);

			TestFalse(TEXT("refused"), LiveEditTest::Rebuild(Instance, Blueprint));

			TestTrue(TEXT("same tree"), Instance->WidgetTree == LiveTree);
			TestNull(TEXT("added widget not live"), LiveEditTest::FindLive<UWidget>(Instance, TEXT("Added")));
			TestEqual(TEXT("not destructed"), Counter.Destructs, 0);
		});

		It("moves a delegate on a field id the class does not declare, as an MVVM context source binds, through a compile", [this]()
		{
			// MVVM binds a context source on its provider widget under the source name with index 0.
			const UE::FieldNotification::FFieldId ContextSourceId(FName(TEXT("ContextSource")), 0);
			const TStrongObjectPtr<UObject> Consumer(NewObject<UTextBlock>(GetTransientPackage()));
			int32 ConsumerCalls = 0;
			Instance->AddFieldValueChangedDelegate(ContextSourceId,
				INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Consumer.Get(),
					[&ConsumerCalls](UObject*, UE::FieldNotification::FFieldId)
					{
						++ConsumerCalls;
					}));
			Instance->BroadcastFieldValueChanged(ContextSourceId);
			TestEqual(TEXT("fixture: fires before the compile"), ConsumerCalls, 1);

			LiveEditTest::Compile(Blueprint);

			UUserWidget* Live = Host->GetWidgetObject();
			if (!TestNotNull(TEXT("an object behind the host"), Live) || !TestTrue(TEXT("a new object"), Live != Instance))
			{
				return;
			}
			Live->BroadcastFieldValueChanged(ContextSourceId);
			TestEqual(TEXT("fires on the rebuilt widget"), ConsumerCalls, 2);
		});

		It("moves a delegate on a field the compile removed, so the rebuilt widget can remove it", [this]()
		{
			FEdGraphPinType BoolType;
			BoolType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
			FBlueprintEditorUtils::AddMemberVariable(Blueprint, TEXT("Removed"), BoolType);
			FBlueprintEditorUtils::SetBlueprintVariableMetaData(Blueprint, TEXT("Removed"), nullptr, FBlueprintMetadata::MD_FieldNotify, TEXT(""));
			LiveEditTest::Compile(Blueprint);
			UUserWidget* Bound = Host->GetWidgetObject();
			const UE::FieldNotification::FFieldId RemovedFieldId = Bound
				? Bound->GetFieldNotificationDescriptor().GetField(Bound->GetClass(), TEXT("Removed"))
				: UE::FieldNotification::FFieldId();
			if (!TestTrue(TEXT("fixture: the field exists"), RemovedFieldId.IsValid()))
			{
				return;
			}
			const TStrongObjectPtr<UObject> Outside(NewObject<UTextBlock>(GetTransientPackage()));
			Bound->AddFieldValueChangedDelegate(RemovedFieldId, INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateWeakLambda(Outside.Get(),
				[](UObject*, UE::FieldNotification::FFieldId)
				{
				}));

			FBlueprintEditorUtils::RemoveMemberVariable(Blueprint, TEXT("Removed"));
			LiveEditTest::Compile(Blueprint);

			UUserWidget* Live = Host->GetWidgetObject();
			if (!TestNotNull(TEXT("an object behind the host"), Live) || !TestTrue(TEXT("a new object"), Live != Bound))
			{
				return;
			}
			TestFalse(TEXT("fixture: the compile removed the field"),
				Live->GetFieldNotificationDescriptor().GetField(Live->GetClass(), TEXT("Removed")).IsValid());
			TestEqual(TEXT("removed through the rebuilt widget"), Live->RemoveAllFieldValueChangedDelegates(Outside.Get()), 1);
		});
	});

	It("runs Event Construct after the compile replaced references to objects compiled in the same batch", [this]()
	{
		// A holder outside the batch points at the child; only reference replacement moves that pointer to the new child.
		UWidgetBlueprint* HolderBlueprint = LiveEditTest::CreateBlueprint(TEXT("CompileHolder"));
		const FName TargetName(TEXT("Target"));
		FEdGraphPinType TargetType;
		TargetType.PinCategory = UEdGraphSchema_K2::PC_Object;
		TargetType.PinSubCategoryObject = UUserWidget::StaticClass();
		FBlueprintEditorUtils::AddMemberVariable(HolderBlueprint, TargetName, TargetType);
		LiveEditTest::Compile(HolderBlueprint);

		// Event Construct writes the class name of Holder.Target into the tooltip.
		UWidgetBlueprint* ParentBlueprint = LiveEditTest::CreateBlueprint(TEXT("CompileBatch"));
		const FName HolderName(TEXT("Holder"));
		FEdGraphPinType HolderType = TargetType;
		HolderType.PinSubCategoryObject = HolderBlueprint->GeneratedClass.Get();
		FBlueprintEditorUtils::AddMemberVariable(ParentBlueprint, HolderName, HolderType);
		UEdGraph* EventGraph = FBlueprintEditorUtils::FindEventGraph(ParentBlueprint);
		FGraphNodeCreator<UK2Node_VariableGet> GetHolderCreator(*EventGraph);
		UK2Node_VariableGet* GetHolder = GetHolderCreator.CreateNode();
		GetHolder->VariableReference.SetSelfMember(HolderName);
		GetHolderCreator.Finalize();
		FGraphNodeCreator<UK2Node_VariableGet> GetTargetCreator(*EventGraph);
		UK2Node_VariableGet* GetTarget = GetTargetCreator.CreateNode();
		GetTarget->VariableReference.SetExternalMember(TargetName, HolderBlueprint->GeneratedClass.Get());
		GetTargetCreator.Finalize();
		UK2Node_CallFunction* GetClass = LiveEditTest::AddCallNode(ParentBlueprint,
			UGameplayStatics::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UGameplayStatics, GetObjectClass)));
		UK2Node_CallFunction* GetClassName = LiveEditTest::AddCallNode(ParentBlueprint,
			UKismetSystemLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, GetClassDisplayName)));
		UK2Node_CallFunction* ToText = LiveEditTest::AddCallNode(ParentBlueprint,
			UKismetTextLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetTextLibrary, Conv_StringToText)));
		UK2Node_CallFunction* SetToolTip = LiveEditTest::AddEventCall(ParentBlueprint, GET_FUNCTION_NAME_CHECKED(UUserWidget, Construct),
			UWidget::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UWidget, SetToolTipText)));
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		Schema->TryCreateConnection(GetHolder->FindPinChecked(HolderName), GetTarget->FindPinChecked(UEdGraphSchema_K2::PN_Self));
		Schema->TryCreateConnection(GetTarget->FindPinChecked(TargetName), GetClass->FindPinChecked(TEXT("Object")));
		Schema->TryCreateConnection(GetClass->GetReturnValuePin(), GetClassName->FindPinChecked(TEXT("Class")));
		Schema->TryCreateConnection(GetClassName->GetReturnValuePin(), ToText->FindPinChecked(TEXT("InString")));
		Schema->TryCreateConnection(ToText->GetReturnValuePin(), SetToolTip->FindPinChecked(TEXT("InToolTipText")));
		LiveEditTest::Compile(ParentBlueprint);

		// A child blueprint compiles and reinstances in the same batch as its parent.
		UWidgetBlueprint* ChildBlueprint = LiveEditTest::CreateBlueprint(TEXT("CompileBatchChild"), ParentBlueprint->GeneratedClass.Get());
		LiveEditTest::Compile(ChildBlueprint);

		UUserWidget* Holder = CreateWidget<UUserWidget>(PIEWorld.World, HolderBlueprint->GeneratedClass.Get());
		UUserWidget* Parent = CreateWidget<UUserWidget>(PIEWorld.World, ParentBlueprint->GeneratedClass.Get());
		UUserWidget* Child = CreateWidget<UUserWidget>(PIEWorld.World, ChildBlueprint->GeneratedClass.Get());
		const FObjectPropertyBase* HolderProperty = FindFProperty<FObjectPropertyBase>(Parent->GetClass(), HolderName);
		const FObjectPropertyBase* TargetProperty = FindFProperty<FObjectPropertyBase>(Holder->GetClass(), TargetName);
		TestTrue(TEXT("fixture: variables Holder and Target"), HolderProperty && TargetProperty);
		if (!HolderProperty || !TargetProperty)
		{
			return;
		}
		HolderProperty->SetObjectPropertyValue_InContainer(Parent, Holder);
		HolderProperty->SetObjectPropertyValue_InContainer(Child, Holder);
		TargetProperty->SetObjectPropertyValue_InContainer(Holder, Child);
		const TSharedRef<SWidget> TakenParent = Parent->TakeWidget();
		const TSharedRef<SWidget> TakenChild = Child->TakeWidget();
		const TSharedPtr<SObjectWidget> ParentHost = LiveEditTest::GetHost(Parent);
		const TSharedPtr<SObjectWidget> ChildHost = LiveEditTest::GetHost(Child);
		ExtraHosts.Append({ ParentHost, ChildHost });
		TestEqual(TEXT("fixture: Construct names the child class"), Parent->GetToolTipText().ToString(), Child->GetClass()->GetName());
		const FObjectKey ParentKey(Parent);
		const FObjectKey ChildKey(Child);

		LiveEditTest::Compile(ParentBlueprint);

		UUserWidget* ParentLive = ParentHost->GetWidgetObject();
		UUserWidget* ChildLive = ChildHost->GetWidgetObject();
		TestTrue(TEXT("parent and child replaced by the same compile"),
			ParentLive && FObjectKey(ParentLive) != ParentKey && ChildLive && FObjectKey(ChildLive) != ChildKey);
		if (!ParentLive || !ChildLive)
		{
			return;
		}
		TestTrue(TEXT("holder points at the new child"), TargetProperty->GetObjectPropertyValue_InContainer(Holder) == ChildLive);
		TestEqual(TEXT("parent Construct saw the new child class"), ParentLive->GetToolTipText().ToString(), ChildLive->GetClass()->GetName());
		TestEqual(TEXT("child Construct saw its new class"), ChildLive->GetToolTipText().ToString(), ChildLive->GetClass()->GetName());
		TestFalse(TEXT("no REINST_ class seen"), ParentLive->GetToolTipText().ToString().Contains(TEXT("REINST_")));
		TestTrue(TEXT("both drawn"), HostDrawsRootOf(ParentHost, ParentLive) && HostDrawsRootOf(ChildHost, ChildLive));
	});

	It("drops a waiting rebuild without a crash or a leak when PIE ends first", [this]()
	{
		UUserWidget* Replacement = NewObject<UUserWidget>(Instance->GetOuter(), Instance->GetClass());
		const TWeakObjectPtr<UUserWidget> WeakInstance(Instance);
		const TWeakObjectPtr<UUserWidget> WeakReplacement(Replacement);

		FCoreUObjectDelegates::OnObjectsReplaced.Broadcast({ { Instance, Replacement } });
		TestTrue(TEXT("the replaced widget stays drawn until references are replaced"), HostDrawsRootOf(Host, Instance));
		Subsystem->HandlePIEEnded(false);
		Subsystem->HandlePIEStarted(false);
		FCoreUObjectDelegates::OnObjectsReinstanced.Broadcast({ { Instance, Replacement } });

		TestTrue(TEXT("no rebuild after PIE ended"), Host->GetWidgetObject() == Instance && !Replacement->GetCachedWidget().IsValid());
		Instance->ReleaseSlateResources(true);
		Host.Reset();
		PIEWorld.Destroy();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		TestFalse(TEXT("replaced widget released"), WeakInstance.IsValid());
		TestFalse(TEXT("replacement released"), WeakReplacement.IsValid());
	});

	It("rebuilds the last replacement behind the original host when a second replacement comes before the rebuild", [this]()
	{
		UUserWidget* FirstReplacement = NewObject<UUserWidget>(Instance->GetOuter(), Instance->GetClass());
		UUserWidget* SecondReplacement = NewObject<UUserWidget>(Instance->GetOuter(), Instance->GetClass());

		FCoreUObjectDelegates::OnObjectsReplaced.Broadcast({ { Instance, FirstReplacement } });
		FCoreUObjectDelegates::OnObjectsReplaced.Broadcast({ { FirstReplacement, SecondReplacement } });
		FCoreUObjectDelegates::OnObjectsReinstanced.Broadcast({ { FirstReplacement, SecondReplacement } });

		TestTrue(TEXT("host draws the last replacement"), HostDrawsRootOf(Host, SecondReplacement));
		TestFalse(TEXT("the first replacement never built"), FirstReplacement->GetCachedWidget().IsValid());
		TestFalse(TEXT("the replaced widget has no Slate"), Instance->GetCachedWidget().IsValid());
	});

	It("initializes the replacement without drawing it when the replaced widget left its host before the rebuild", [this]()
	{
		UUserWidget* Replacement = NewObject<UUserWidget>(Instance->GetOuter(), Instance->GetClass());

		FCoreUObjectDelegates::OnObjectsReplaced.Broadcast({ { Instance, Replacement } });
		Instance->RemoveFromParent();
		Instance->ReleaseSlateResources(true);
		Host.Reset();
		FCoreUObjectDelegates::OnObjectsReinstanced.Broadcast({ { Instance, Replacement } });

		TestTrue(TEXT("replacement initialized from the class"), Replacement->WidgetTree && LiveEditTest::FindLive<UWidget>(Replacement, TEXT("Label")));
		TestFalse(TEXT("replacement not drawn"), Replacement->GetCachedWidget().IsValid());
	});

	Describe("a nested user widget", [this]()
	{
		BeforeEach([this]()
		{
			Inner = LiveEditTest::CreateBlueprint(TEXT("CompileInner"));
			LiveEditTest::AddNamed(Inner, UTextBlock::StaticClass(), TEXT("InnerLabel"), Inner->WidgetTree->RootWidget);
			LiveEditTest::AddNamed(Inner, UNamedSlot::StaticClass(), TEXT("Content"), Inner->WidgetTree->RootWidget);
			LiveEditTest::Compile(Inner);

			Outer = LiveEditTest::CreateBlueprint(TEXT("CompileOuter"));
			UWidget* InnerTemplate = LiveEditTest::AddNamed(Outer, Inner->GeneratedClass.Get(), TEXT("InnerWidget"), Outer->WidgetTree->RootWidget);
			InnerTemplate->SetRenderOpacity(0.5f);
			UWidget* Supplied = Outer->WidgetTree->ConstructWidget<UWidget>(UTextBlock::StaticClass(), TEXT("Supplied"));
			UWidgetBlueprintEditorSubsystem::AddNewContentToNamedSlot(Outer, Cast<INamedSlotInterface>(InnerTemplate), TEXT("Content"), Supplied);
			LiveEditTest::Compile(Outer);

			UUserWidget* OuterInstance = CreateWidget<UUserWidget>(PIEWorld.World, Outer->GeneratedClass.Get());
			const TSharedRef<SWidget> TakenWidget = OuterInstance->TakeWidget();
			OuterHost = LiveEditTest::GetHost(OuterInstance);
			ExtraHosts.Add(OuterHost);
		});

		AfterEach([this]()
		{
			OuterHost.Reset();
			Inner = nullptr;
			Outer = nullptr;
		});

		It("survives a compile of its own class", [this]()
		{
			UUserWidget* OuterInstance = OuterHost->GetWidgetObject();
			UUserWidget* OldInner = LiveEditTest::FindLive<UUserWidget>(OuterInstance, TEXT("InnerWidget"));
			TestTrue(TEXT("fixture draws the nested widget"), IsDrawnUnder(OldInner, OuterHost));
			if (!OldInner)
			{
				return;
			}
			const TSharedPtr<SObjectWidget> InnerHost = LiveEditTest::GetHost(OldInner);
			LiveEditTest::AddNamed(Inner, UTextBlock::StaticClass(), TEXT("Extra"), Inner->WidgetTree->RootWidget);

			LiveEditTest::Compile(Inner);

			UUserWidget* OuterLive = OuterHost->GetWidgetObject();
			UUserWidget* NewInner = LiveEditTest::FindLive<UUserWidget>(OuterLive, TEXT("InnerWidget"));
			TestTrue(TEXT("outer widget kept"), OuterLive == OuterInstance);
			TestTrue(TEXT("nested widget is a new object"), NewInner && NewInner != OldInner);
			if (!NewInner)
			{
				return;
			}
			TestTrue(TEXT("nested widget keeps its outer SObjectWidget"), LiveEditTest::GetHost(NewInner) == InnerHost);
			TestTrue(TEXT("nested host draws the new root"), HostDrawsRootOf(InnerHost, NewInner));
			TestTrue(TEXT("nested widget drawn inside the outer widget"), IsDrawnUnder(NewInner, OuterHost));
			TestTrue(TEXT("nested tree matches the compiled class"), IsDrawnUnder(LiveEditTest::FindLive<UWidget>(NewInner, TEXT("Extra")), OuterHost));
			TestEqual(TEXT("override from the outer blueprint kept"), NewInner->GetRenderOpacity(), 0.5f);
			TestTrue(TEXT("Slot kept in the outer panel"), NewInner->Slot && NewInner->GetParent() == OuterLive->GetRootWidget());
			const UWidget* Supplied = NewInner->GetContentForSlot(TEXT("Content"));
			TestTrue(TEXT("named slot content from the outer tree kept and drawn"), Supplied && Supplied->IsIn(OuterLive->WidgetTree) && IsDrawnUnder(Supplied, OuterHost));
		});

		It("survives a compile of its parent's class", [this]()
		{
			UUserWidget* OuterInstance = OuterHost->GetWidgetObject();
			const UWidget* OldInner = LiveEditTest::FindLive<UWidget>(OuterInstance, TEXT("InnerWidget"));
			LiveEditTest::AddNamed(Outer, UTextBlock::StaticClass(), TEXT("OuterExtra"), Outer->WidgetTree->RootWidget);

			LiveEditTest::Compile(Outer);

			UUserWidget* OuterLive = OuterHost->GetWidgetObject();
			TestTrue(TEXT("outer widget is a new object"), OuterLive && OuterLive != OuterInstance);
			if (!OuterLive)
			{
				return;
			}
			TestTrue(TEXT("outer host draws the new root"), HostDrawsRootOf(OuterHost, OuterLive));
			TestTrue(TEXT("outer tree matches the compiled class"), IsDrawnUnder(LiveEditTest::FindLive<UWidget>(OuterLive, TEXT("OuterExtra")), OuterHost));
			UUserWidget* NewInner = LiveEditTest::FindLive<UUserWidget>(OuterLive, TEXT("InnerWidget"));
			TestTrue(TEXT("nested widget is a new object in the new tree"), NewInner && NewInner != OldInner && NewInner->IsIn(OuterLive));
			TestTrue(TEXT("nested widget drawn inside the outer widget"), IsDrawnUnder(NewInner, OuterHost));
			TestTrue(TEXT("nested widget draws its own tree"), IsDrawnUnder(LiveEditTest::FindLive<UWidget>(NewInner, TEXT("InnerLabel")), OuterHost));
			TestEqual(TEXT("override from the outer blueprint kept"), NewInner ? NewInner->GetRenderOpacity() : -1.0f, 0.5f);
			const UWidget* Supplied = NewInner ? NewInner->GetContentForSlot(TEXT("Content")) : nullptr;
			TestTrue(TEXT("named slot content drawn"), Supplied && Supplied->IsIn(OuterLive->WidgetTree) && IsDrawnUnder(Supplied, OuterHost));
		});

		It("reports a rebuild in progress to the replaced widget's Destruct and the replacement's Construct, not to the widgets inside them", [this]()
		{
			const FObjectKey OldOuter(OuterHost->GetWidgetObject());
			LiveEditTest::AddNamed(Outer, UTextBlock::StaticClass(), TEXT("OuterExtra"), Outer->WidgetTree->RootWidget);

			LiveEditTest::FLiveRebuildProbe Probe;
			LiveEditTest::Compile(Outer);

			UUserWidget* OuterLive = OuterHost->GetWidgetObject();
			TestTrue(TEXT("outer widget is a new object"), OuterLive && FObjectKey(OuterLive) != OldOuter);
			TestEqual(TEXT("the replaced widget"), Probe.Describe(OldOuter), TEXT("Destruct true"));
			TestEqual(TEXT("the replacement"), Probe.Describe(FObjectKey(OuterLive)), TEXT("Construct true"));
			const TPair<int32, int32> Others = Probe.CountOthers({ OldOuter, FObjectKey(OuterLive) });
			TestTrue(TEXT("the widgets inside were constructed"), Others.Key >= 1);
			TestEqual(TEXT("no widget inside sees a rebuild in progress"), Others.Value, 0);
			TestFalse(TEXT("false for the replacement afterwards"), UUserWidget::IsLiveRebuildInProgress(OuterLive));
		});
	});

	Describe("Slate that a live rebuild keeps", [this]()
	{
		/** A list in the instance's tree with two items and the first selected, painted so that it generated its rows. */
		struct FListFixture
		{
			UWidgetBlueprint* EntryBlueprint = nullptr;
			UListView* List = nullptr;
			TArray<UObject*> Items;
			TArray<UUserWidget*> Entries;
			TSharedPtr<SWindow> Window;

			/** Returns the displayed entry of the row that shows Item. */
			UUserWidget* FindEntry(const UObject* Item) const
			{
				UUserWidget* const* Entry = Entries.FindByPredicate([Item](UUserWidget* Candidate)
				{
					return UUserObjectListEntryLibrary::GetListItemObject(Candidate) == Item;
				});
				return Entry ? *Entry : nullptr;
			}
		};

		const auto CreateListFixture = [this](FListFixture& Fixture)
		{
			Fixture.EntryBlueprint = LiveEditTest::CreateBlueprint(TEXT("RowEntry"));
			FBlueprintEditorUtils::ImplementNewInterface(Fixture.EntryBlueprint, UUserObjectListEntry::StaticClass()->GetClassPathName());
			LiveEditTest::Compile(Fixture.EntryBlueprint);
			Fixture.List = Instance->WidgetTree->ConstructWidget<UListView>(UListView::StaticClass(), TEXT("RowList"));
			FindFProperty<FClassProperty>(UListViewBase::StaticClass(), TEXT("EntryWidgetClass"))
				->SetObjectPropertyValue_InContainer(Fixture.List, Fixture.EntryBlueprint->GeneratedClass);
			Fixture.Items = { NewObject<UTextBlock>(GetTransientPackage()), NewObject<UTextBlock>(GetTransientPackage()) };
			Fixture.List->SetListItems(Fixture.Items);
			Cast<UPanelWidget>(Instance->GetRootWidget())->AddChild(Fixture.List);
			Fixture.List->SetSelectedItem(Fixture.Items[0]);

			// Painting ticks the list view, which generates its rows.
			const FVector2f WindowSize(400.0f, 400.0f);
			Fixture.Window = SNew(SWindow).ClientSize(WindowSize);
			Fixture.Window->SetContent(Host.ToSharedRef());
			Fixture.Window->SlatePrepass(1.0f);
			FHittestGrid HittestGrid;
			const FGeometry RootGeometry = FGeometry::MakeRoot(WindowSize, FSlateLayoutTransform());
			FSlateWindowElementList ElementList(Fixture.Window.ToSharedRef());
			Host->Paint(FPaintArgs(nullptr, HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f), RootGeometry,
				RootGeometry.GetLayoutBoundingRect(), ElementList, 0, FWidgetStyle(), true);
			if (const TSharedPtr<SWidget> ListWidget = Fixture.List->GetCachedWidget())
			{
				ListWidget->Tick(ListWidget->GetCachedGeometry(), 0.0, 0.0f);
			}
			Fixture.Entries = Fixture.List->GetDisplayedEntryWidgets();
		};

		// Records what a row tells its entry, through an extension that a compile carries to the replacing entry.
		const auto RecordEntryEvents = [](UUserWidget& Entry, const UObject* FirstItem)
		{
			const TSharedRef<TArray<FString>> Events = MakeShared<TArray<FString>>();
			UListEntryEventExtension* Extension = Entry.AddExtension<UListEntryEventExtension>();
			Extension->OnEntryReleased().AddLambda([Events]()
			{
				Events->Emplace(TEXT("Released"));
			});
			Extension->OnListItemObjectSet().AddLambda([Events, FirstItem](UObject* Item)
			{
				Events->Emplace(Item == FirstItem ? TEXT("Item 0") : TEXT("Other item"));
			});
			Extension->OnItemSelectionChanged().AddLambda([Events](bool bIsSelected)
			{
				Events->Emplace(bIsSelected ? TEXT("Selected") : TEXT("Deselected"));
			});
			return Events;
		};

		// The list generates SObjectTableRow<UObject*> rows, whose active timer runs this selection check.
		const auto RunSelectionCheck = [](const UUserWidget* Entry)
		{
			StaticCastSharedPtr<SObjectTableRow<UObject*>>(Entry->GetCachedWidget())->DetectItemSelectionChanged(0.0, 0.0f);
		};

		It("points the reflection metadata of the kept host at the replacing widget", [this]()
		{
			TestTrue(TEXT("fixture: the host's metadata names the widget"), FReflectionMetaData::GetWidgetSourceObject(Host.Get()) == Instance);

			LiveEditTest::Compile(Blueprint);

			UUserWidget* Live = Host->GetWidgetObject();
			TestTrue(TEXT("a new object"), Live && Live != Instance);
			TestTrue(TEXT("the host's metadata names the new object"), Live && FReflectionMetaData::GetWidgetSourceObject(Host.Get()) == Live);
		});

		It("replays item and selection to a list entry that a compile replaced", [this, CreateListFixture, RecordEntryEvents, RunSelectionCheck]()
		{
			FListFixture Fixture;
			CreateListFixture(Fixture);
			UUserWidget* OldEntry = Fixture.FindEntry(Fixture.Items[0]);
			TestNotNull(TEXT("fixture: a row shows the first item"), OldEntry);
			if (!OldEntry)
			{
				return;
			}
			const TSharedPtr<const IObjectTableRow> Row = IObjectTableRow::ObjectRowFromUserWidget(OldEntry);
			const TSharedRef<TArray<FString>> Events = RecordEntryEvents(*OldEntry, Fixture.Items[0]);
			RunSelectionCheck(OldEntry);
			TestEqual(TEXT("fixture: the old entry is told its item is selected"), FString::Join(*Events, TEXT(", ")), FString(TEXT("Selected")));
			Events->Reset();

			LiveEditTest::Compile(Fixture.EntryBlueprint);

			UUserWidget* NewEntry = Row ? Row->GetUserWidget() : nullptr;
			TestTrue(TEXT("the row hosts a new entry"), NewEntry && NewEntry != OldEntry);
			TestEqual(TEXT("the row released the new entry, set its item"), FString::Join(*Events, TEXT(", ")), FString(TEXT("Released, Item 0")));
			Events->Reset();
			if (NewEntry)
			{
				RunSelectionCheck(NewEntry);
			}
			TestEqual(TEXT("the new entry is told that its item is selected"), FString::Join(*Events, TEXT(", ")), FString(TEXT("Selected")));
			Cast<UPanelWidget>(Instance->GetRootWidget())->RemoveChild(Fixture.List);
		});

		It("replays item and selection to a list entry rebuilt from its tree", [this, CreateListFixture, RecordEntryEvents, RunSelectionCheck]()
		{
			FListFixture Fixture;
			CreateListFixture(Fixture);
			UUserWidget* Entry = Fixture.FindEntry(Fixture.Items[0]);
			TestNotNull(TEXT("fixture: a row shows the first item"), Entry);
			if (!Entry)
			{
				return;
			}
			const TSharedRef<TArray<FString>> Events = RecordEntryEvents(*Entry, Fixture.Items[0]);
			RunSelectionCheck(Entry);
			Events->Reset();

			TestTrue(TEXT("reports the rebuild"), LiveEditTest::Rebuild(Entry, Fixture.EntryBlueprint));

			TestEqual(TEXT("the row released the entry, then set its item"), FString::Join(*Events, TEXT(", ")), FString(TEXT("Released, Item 0")));
			Events->Reset();
			RunSelectionCheck(Entry);
			TestEqual(TEXT("the entry is told again that its item is selected"), FString::Join(*Events, TEXT(", ")), FString(TEXT("Selected")));
			Cast<UPanelWidget>(Instance->GetRootWidget())->RemoveChild(Fixture.List);
		});

		It("leaves a pooled list entry that a rebuild finds without an item alone", [this, CreateListFixture, RecordEntryEvents]()
		{
			FListFixture Fixture;
			CreateListFixture(Fixture);
			UUserWidget* PooledEntry = Fixture.FindEntry(Fixture.Items[0]);
			TestNotNull(TEXT("fixture: a row shows the first item"), PooledEntry);
			if (!PooledEntry)
			{
				return;
			}
			Fixture.List->SetListItems(TArray<UObject*>());
			if (const TSharedPtr<SWidget> ListWidget = Fixture.List->GetCachedWidget())
			{
				ListWidget->Tick(ListWidget->GetCachedGeometry(), 0.0, 0.0f);
			}
			TestFalse(TEXT("fixture: the entry went back to the pool"), Fixture.List->GetDisplayedEntryWidgets().Contains(PooledEntry));
			TestTrue(TEXT("fixture: the pooled entry keeps its row"), PooledEntry->GetCachedWidget().IsValid());
			const TSharedRef<TArray<FString>> Events = RecordEntryEvents(*PooledEntry, Fixture.Items[0]);

			TestTrue(TEXT("reports the rebuild"), LiveEditTest::Rebuild(PooledEntry, Fixture.EntryBlueprint));

			TestEqual(TEXT("the row tells the pooled entry nothing"), FString::Join(*Events, TEXT(", ")), FString());
			Cast<UPanelWidget>(Instance->GetRootWidget())->RemoveChild(Fixture.List);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
