// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/LatentActionManager.h"
#include "Engine/World.h"
#include "MediaPlate.h"
#include "MediaPlateComponent.h"

namespace UE::MediaPlate::OpenLatentWithoutSourceTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A game world with one media plate in it, destroyed when the scope ends. */
	struct FOpenLatentPlateWorld
	{
		UWorld* World = nullptr;
		AMediaPlate* Plate = nullptr;
		UMediaPlateComponent* Component = nullptr;

		explicit FOpenLatentPlateWorld(FAutomationTestBase& InTest)
		{
			if (!GEngine)
			{
				InTest.AddError(TEXT("The engine is not initialized."));
				return;
			}
			// Without shader compilation the plate material reports no texture parameters; that is not what these tests check.
			InTest.AddExpectedMessagePlain(TEXT("doesn't have any texture parameters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			Plate = World->SpawnActor<AMediaPlate>();
			Component = Plate ? Plate->MediaPlateComponent.Get() : nullptr;
			if (!Component)
			{
				InTest.AddError(TEXT("Could not spawn a media plate with a component."));
			}
		}

		~FOpenLatentPlateWorld()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}

		bool IsReady() const
		{
			return Component != nullptr;
		}
	};
}

// OpenLatent queues one action per callback target and UUID. With no media source the player never becomes ready,
// so the action keeps waiting while time remains and reports failure once the time out has passed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateOpenLatentNoSourceTest, "Media.Plate.Contract.Component.OpenLatentWithoutSourceFailsAtTimeout", UE::MediaPlate::OpenLatentWithoutSourceTests::TestFlags)
bool FMediaPlateOpenLatentNoSourceTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::OpenLatentWithoutSourceTests::FOpenLatentPlateWorld PlateWorld(*this);
	if (!PlateWorld.IsReady())
	{
		return false;
	}
	UMediaPlateComponent* Component = PlateWorld.Component;
	AMediaPlate* CallbackTarget = PlateWorld.Plate;
	Component->SelectMediaSourceAsset(nullptr);

	// The plate has nothing to open, which it reports when it is visible.
	AddExpectedMessagePlain(TEXT("Open Failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// The action must end for exactly this reason, once.
	AddExpectedMessagePlain(TEXT("Media Plate Open Latent: Timed out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FLatentActionManager& LatentManager = PlateWorld.World->GetLatentActionManager();
	// No resume link: the test checks the action itself, not a Blueprint continuation.
	const FLatentActionInfo LatentInfo(INDEX_NONE, 4711, TEXT(""), CallbackTarget);
	constexpr float Timeout = 0.25f;

	bool bSuccess = true;
	Component->OpenLatent(PlateWorld.World, LatentInfo, Timeout, false, bSuccess);
	TestFalse(TEXT("OpenLatent clears the output before the action runs"), bSuccess);
	TestEqual(TEXT("OpenLatent queues one action for the callback target"), LatentManager.GetNumActionsForObject(CallbackTarget), 1);
	TestTrue(TEXT("The action starts opening the plate"), Component->IsMediaPlatePlaying());

	bool bSecondSuccess = true;
	Component->OpenLatent(PlateWorld.World, LatentInfo, Timeout, false, bSecondSuccess);
	TestFalse(TEXT("A repeated call also clears its output"), bSecondSuccess);
	TestEqual(TEXT("A repeated call with the same UUID does not queue a second action"), LatentManager.GetNumActionsForObject(CallbackTarget), 1);

	// Set the output to the success value: the action may only write it when it ends.
	bSuccess = true;
	LatentManager.BeginFrame();
	LatentManager.ProcessLatentActions(CallbackTarget, 0.1f);
	TestEqual(TEXT("The action keeps waiting while time remains"), LatentManager.GetNumActionsForObject(CallbackTarget), 1);
	TestTrue(TEXT("A waiting action does not write its output"), bSuccess);

	LatentManager.BeginFrame();
	LatentManager.ProcessLatentActions(CallbackTarget, 0.2f);
	TestEqual(TEXT("The action ends once the time out has passed"), LatentManager.GetNumActionsForObject(CallbackTarget), 0);
	TestFalse(TEXT("The timed out action reports failure"), bSuccess);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
