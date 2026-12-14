// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "DaySequence.h"
#include "DaySequenceActor.h"
#include "DaySequenceCollectionAsset.h"
#include "Editor.h"
#include "Engine/World.h"
#include "EntitySystem/MovieSceneEntitySystemLinker.h"
#include "EntitySystem/MovieSceneInstanceRegistry.h"
#include "EntitySystem/MovieSceneSequenceInstance.h"
#include "EntitySystem/MovieSceneSharedPlaybackState.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/PlayerStart.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/IConsoleManager.h"
#include "IAssetViewport.h"
#include "LevelEditor.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "MovieSceneTrack.h"
#include "Sections/MovieSceneSubSection.h"
#include "Settings/LevelEditorPlaySettings.h"
#include "Tests/AutomationCommon.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

namespace UE::DaySequence::Tests
{
	constexpr float PlayInEditorTimeoutSeconds = 60.0f;
	constexpr float EvaluationTimeoutSeconds = 20.0f;

	struct FPIETeardownTestState
	{
		TWeakObjectPtr<ADaySequenceActor> Actor;
		TWeakObjectPtr<UMovieSceneEntitySystemLinker> Linker;
		FDelegateHandle WorldCleanupHandle;
		int32 PreviousFrameBudget = 0;
		int32 InstancesAfterEndPlay = INDEX_NONE;
	};

	/** PIE in a full project logs unrelated errors, so only ensures and sequence evaluation logs fail the test. */
	class FPIETeardownTestBase : public FAutomationTestBase
	{
	public:
		FPIETeardownTestBase(const FString& InName, const bool bInComplexTask)
			: FAutomationTestBase(InName, bInComplexTask)
		{
		}

		virtual bool ShouldCaptureLogCategory(const FName& Category) const override
		{
			static const TSet<FName> Categories = { TEXT("LogOutputDevice"), TEXT("LogMovieScene"), TEXT("LogMovieSceneECS"), TEXT("LogDaySequence") };
			return Categories.Contains(Category);
		}
	};

	UWorld* NewMap()
	{
		UE::FUnattendedScriptScope UnattendedScriptGuard;
		return GEditor->NewMap(/*bIsPartitionedWorld=*/false);
	}

	UMovieSceneEntitySystemLinker* FindPlayerLinker(const ADaySequenceActor* Actor)
	{
		const UDaySequence* RootSequence = Actor ? Actor->GetRootSequence() : nullptr;
		if (!RootSequence)
		{
			return nullptr;
		}

		for (TObjectIterator<UMovieSceneEntitySystemLinker> It; It; ++It)
		{
			if (It->GetOuter() != Actor->GetWorld())
			{
				continue;
			}

			for (const UE::MovieScene::FSequenceInstance& Instance : It->GetInstanceRegistry()->GetSparseInstances())
			{
				if (Instance.IsRootSequence() && Instance.GetSharedPlaybackState()->GetRootSequence() == RootSequence)
				{
					return *It;
				}
			}
		}
		return nullptr;
	}

	int32 CountSubInstances(const UMovieSceneEntitySystemLinker* Linker)
	{
		int32 Count = 0;
		for (const UE::MovieScene::FSequenceInstance& Instance : Linker->GetInstanceRegistry()->GetSparseInstances())
		{
			if (!Instance.IsRootSequence())
			{
				++Count;
			}
		}
		return Count;
	}

	/** A sub instance its root no longer tracks is pending destruction by the runner. */
	bool HasSubInstancePendingDestroy(const UMovieSceneEntitySystemLinker* Linker)
	{
		const UE::MovieScene::FInstanceRegistry* Registry = Linker->GetInstanceRegistry();
		for (const UE::MovieScene::FSequenceInstance& Instance : Registry->GetSparseInstances())
		{
			if (Instance.IsRootSequence() || !Registry->IsHandleValid(Instance.GetRootInstanceHandle()))
			{
				continue;
			}

			const UE::MovieScene::FSequenceInstance& RootInstance = Registry->GetInstance(Instance.GetRootInstanceHandle());
			if (RootInstance.FindSubInstance(Instance.GetSequenceID()) != Instance.GetInstanceHandle())
			{
				return true;
			}
		}
		return false;
	}

	UDaySequenceCollectionAsset* CreateCollection(int32 NumSequences)
	{
		UDaySequenceCollectionAsset* Collection = NewObject<UDaySequenceCollectionAsset>(GetTransientPackage(), NAME_None, RF_Transient);
		for (int32 Index = 0; Index < NumSequences; ++Index)
		{
			UDaySequence* Sequence = NewObject<UDaySequence>(GetTransientPackage(), NAME_None, RF_Transient);
			Sequence->Initialize(RF_Transient);

			UMovieScene* MovieScene = Sequence->GetMovieScene();
			MovieScene->SetPlaybackRange(0, MovieScene->GetTickResolution().AsFrameNumber(60.0).Value);

			Collection->DaySequences.Add(FDaySequenceCollectionEntry(Sequence));
		}
		return Collection;
	}
}

/**
 * Ends PIE while a budgeted DaySequence evaluation is in flight with a sub sequence instance pending destruction,
 * and checks that ADaySequenceActor::EndPlay leaves no instance holding SharedPlaybackState past its root instance.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FDaySequencePIETeardownSharedPlaybackStateTest, UE::DaySequence::Tests::FPIETeardownTestBase, "DaySequence.PIE.TeardownSharedPlaybackState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDaySequencePIETeardownSharedPlaybackStateTest::RunTest(const FString& Parameters)
{
	using namespace UE::DaySequence::Tests;

	UWorld* EditorWorld = NewMap();
	if (!TestNotNull(TEXT("New blank map"), EditorWorld))
	{
		return false;
	}
	EditorWorld->GetWorldSettings()->DefaultGameMode = AGameModeBase::StaticClass();
	EditorWorld->SpawnActor<APlayerStart>(FVector::ZeroVector, FRotator::ZeroRotator);

	IConsoleVariable* FrameBudgetCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TimeOfDay.FrameBudget"));
	if (!TestNotNull(TEXT("TimeOfDay.FrameBudget console variable"), FrameBudgetCVar))
	{
		return false;
	}

	TSharedRef<FPIETeardownTestState> State = MakeShared<FPIETeardownTestState>();

	// A one microsecond budget makes every evaluation span several frames.
	State->PreviousFrameBudget = FrameBudgetCVar->GetInt();
	FrameBudgetCVar->Set(1, ECVF_SetByCode);

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([]()
	{
		FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));

		ULevelEditorPlaySettings* PlaySettings = DuplicateObject<ULevelEditorPlaySettings>(GetDefault<ULevelEditorPlaySettings>(), GetTransientPackage());
		PlaySettings->SetPlayNetMode(EPlayNetMode::PIE_Standalone);
		PlaySettings->SetPlayNumberOfClients(1);

		FRequestPlaySessionParams Params;
		Params.DestinationSlateViewport = LevelEditorModule.GetFirstActiveViewport();
		Params.EditorPlaySettings = PlaySettings;
		Params.GameModeOverride = AGameModeBase::StaticClass();
		GEditor->RequestPlaySession(Params);
		return true;
	}));

	ADD_LATENT_AUTOMATION_COMMAND(FUntilCommand([]()
	{
		return GEditor->PlayWorld != nullptr;
	},
	[this]()
	{
		AddError(TEXT("Play In Editor didn't start in time."));
		return true;
	}, PlayInEditorTimeoutSeconds));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		UWorld* PlayWorld = GEditor->PlayWorld;
		if (!PlayWorld)
		{
			return true;
		}

		ADaySequenceActor* Actor = PlayWorld->SpawnActorDeferred<ADaySequenceActor>(ADaySequenceActor::StaticClass(), FTransform::Identity);
		if (!TestNotNull(TEXT("Spawned DaySequenceActor"), Actor))
		{
			return true;
		}

		Actor->DaySequenceCollections.Add(CreateCollection(2));

		// A non-zero update interval makes the player flush with its frame budget.
		FFloatProperty* UpdateIntervalProperty = FindFProperty<FFloatProperty>(ADaySequenceActor::StaticClass(), TEXT("SequenceUpdateInterval"));
		if (TestNotNull(TEXT("SequenceUpdateInterval property"), UpdateIntervalProperty))
		{
			UpdateIntervalProperty->SetPropertyValue_InContainer(Actor, 0.001f);
		}

		Actor->FinishSpawning(FTransform::Identity);
		State->Actor = Actor;

		State->WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddLambda([State](UWorld* World, bool bSessionEnded, bool bCleanupResources)
		{
			UMovieSceneEntitySystemLinker* Linker = State->Linker.Get();
			if (Linker && Linker->GetTypedOuter<UWorld>() == World)
			{
				State->InstancesAfterEndPlay = Linker->GetInstanceRegistry()->GetSparseInstances().Num();
			}
		});
		return true;
	}));

	// Wait until the player has evaluated and created both sub sequence instances.
	ADD_LATENT_AUTOMATION_COMMAND(FUntilCommand([State]()
	{
		UMovieSceneEntitySystemLinker* Linker = FindPlayerLinker(State->Actor.Get());
		State->Linker = Linker;
		return Linker && CountSubInstances(Linker) == 2;
	},
	[this]()
	{
		AddError(TEXT("The DaySequence player never created its sub sequence instances."));
		return true;
	}, EvaluationTimeoutSeconds));

	// Mute one sub section the way condition changes do, so the next evaluation destroys its sub instance.
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		ADaySequenceActor* Actor = State->Actor.Get();
		UDaySequence* RootSequence = Actor ? Actor->GetRootSequence() : nullptr;
		if (!RootSequence)
		{
			return true;
		}

		for (UMovieSceneTrack* Track : RootSequence->GetMovieScene()->GetTracks())
		{
			const TArray<UMovieSceneSection*>& Sections = Track->GetAllSections();
			if (UMovieSceneSubSection* SubSection = Sections.Num() > 0 ? Cast<UMovieSceneSubSection>(Sections[0]) : nullptr)
			{
				SubSection->SetIsLocked(false);
				SubSection->MarkAsChanged();
				SubSection->SetIsActive(false);
				SubSection->SetIsLocked(true);
				return true;
			}
		}

		AddError(TEXT("The DaySequence root sequence has no sub section."));
		return true;
	}));

	// End PIE immediately while the runner still holds the muted sub instance for destruction.
	ADD_LATENT_AUTOMATION_COMMAND(FUntilCommand([State]()
	{
		UMovieSceneEntitySystemLinker* Linker = State->Linker.Get();
		if (!Linker || !HasSubInstancePendingDestroy(Linker))
		{
			return false;
		}

		GEditor->EndPlayMap();
		return true;
	},
	[this]()
	{
		AddError(TEXT("The DaySequence player never had a sub sequence instance pending destruction during evaluation."));
		GEditor->RequestEndPlayMap();
		return true;
	}, EvaluationTimeoutSeconds));

	ADD_LATENT_AUTOMATION_COMMAND(FUntilCommand([]()
	{
		return GEditor->PlayWorld == nullptr;
	},
	[this]()
	{
		AddError(TEXT("Play In Editor didn't end in time."));
		return true;
	}, PlayInEditorTimeoutSeconds));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, FrameBudgetCVar]()
	{
		FWorldDelegates::OnWorldCleanup.Remove(State->WorldCleanupHandle);
		FrameBudgetCVar->Set(State->PreviousFrameBudget, ECVF_SetByCode);

		TestEqual(TEXT("Sequence instances left in the DaySequence linker after EndPlay"), State->InstancesAfterEndPlay, 0);

		NewMap();
		return true;
	}));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
