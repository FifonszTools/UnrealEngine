// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Blueprint/BlueprintExceptionInfo.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Math/Transform.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/Script.h"
#include "UObject/Stack.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitSettings
{
	/** The data asset class is not exported from its module, so it is found and made through reflection, as a script does. */
	static UNetworkPhysicsSettingsDataAsset* NewSettingsAsset()
	{
		UClass* AssetClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.NetworkPhysicsSettingsDataAsset"));
		return AssetClass ? static_cast<UNetworkPhysicsSettingsDataAsset*>(NewObject<UObject>(GetTransientPackage(), AssetClass)) : nullptr;
	}

	/** Settings is private to the data asset, so it is written through reflection, as an editor or script edit does. */
	static FNetworkPhysicsSettingsData* GetAssetSettings(UNetworkPhysicsSettingsDataAsset* Asset)
	{
		const FStructProperty* SettingsProperty = Asset ? FindFProperty<FStructProperty>(Asset->GetClass(), TEXT("Settings")) : nullptr;
		return SettingsProperty ? SettingsProperty->ContainerPtrToValuePtr<FNetworkPhysicsSettingsData>(Asset) : nullptr;
	}

	static AStaticMeshActor* SpawnMovableActor(UWorld& World, bool bWithMesh)
	{
		AStaticMeshActor* Actor = World.SpawnActor<AStaticMeshActor>();
		UStaticMeshComponent* MeshComponent = Actor->GetStaticMeshComponent();
		MeshComponent->SetMobility(EComponentMobility::Movable);
		if (bWithMesh)
		{
			MeshComponent->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
		}
		return Actor;
	}

	/** The asset is a class default in production; a component made at runtime gets it before it registers. */
	static UNetworkPhysicsSettingsComponent* AddSettingsComponent(AActor& Actor, UNetworkPhysicsSettingsDataAsset* Asset)
	{
		UNetworkPhysicsSettingsComponent* SettingsComponent = NewObject<UNetworkPhysicsSettingsComponent>(&Actor);
		SettingsComponent->SettingsDataAsset = Asset;
		Actor.AddInstanceComponent(SettingsComponent);
		SettingsComponent->RegisterComponent();
		return SettingsComponent;
	}

	static int32 ReadInputsToNetworkOwner(const UNetworkPhysicsComponent& Component)
	{
		const FUInt16Property* Property = FindFProperty<FUInt16Property>(UNetworkPhysicsComponent::StaticClass(), TEXT("InputsToNetwork_Owner"));
		return Property ? static_cast<int32>(Property->GetPropertyValue_InContainer(&Component)) : INDEX_NONE;
	}

	/** What the physics thread half of a settings component holds, copied out on the physics thread. */
	struct FPhysicsThreadRead
	{
		TSharedPtr<const FNetworkPhysicsSettingsData> Settings;
		bool bRead = false;
	};

	/** The script errors raised while the recorder is bound. */
	struct FScriptErrorLog
	{
		int32 NumUserRaisedErrors = 0;
		int32 NumOtherExceptions = 0;
		FString LastUserRaisedError;
	};

	struct FSetSettingsDataAssetParams
	{
		UNetworkPhysicsSettingsDataAsset* InSettingsDataAsset = nullptr;
	};
}

/** Unit.Settings: the per-actor settings block of the network physics component and how it reaches the game thread and the physics thread. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSettingsSpec, "Unit.Settings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up without a host and returns the server world; null after a failed set-up. */
	UWorld* SetUpServerWorld();
	/** Copies what the physics thread half of Component holds during one more tick; bOutRead is false when there is no such half. */
	TSharedPtr<const FNetworkPhysicsSettingsData> ReadPhysicsThreadSettings(UWorld* World, const UNetworkPhysicsSettingsComponent* Component, bool& bOutRead);
	/** U-SET-01 by behaviour: the owner input count a component caches when it initializes beside a settings component. */
	int32 InitializeComponentAndReadInputCount(UWorld* World, UNetworkPhysicsSettingsDataAsset* Asset);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSettingsSpec)

void FNetPhysUnitSettingsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitSettings;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-SET-01 Compare overrides fall back to the caller's flag"), [this]()
	{
		UNetworkPhysicsSettingsDataAsset* Asset = NewSettingsAsset();
		const TStrongObjectPtr<UObject> AssetKeeper(Asset);
		FNetworkPhysicsSettingsData* Data = GetAssetSettings(Asset);
		if (!Check(TEXT("U-SET-01.1"), Data != nullptr, TEXT("the settings data asset or its Settings property was not found through reflection")))
		{
			return;
		}
		CA_ASSUME(Data != nullptr);
		FNetworkPhysicsSettingsNetworkPhysicsComponent& Settings = Data->NetworkPhysicsComponentSettings;

		/** The console variables are on, so a fallback to them instead of the caller's flag shows as true where false is expected. */
		FScopedNetPhysicsSettings CVars;
		const bool bCVarsSet = CVars.SetInt(TEXT("np2.Resim.CompareStateToTriggerRewind"), 1)
			&& CVars.SetInt(TEXT("np2.Resim.CompareStateToTriggerRewind.IncludeSimProxies"), 1)
			&& CVars.SetInt(TEXT("np2.Resim.CompareInputToTriggerRewind"), 1);
		Check(TEXT("U-SET-01.2"), bCVarsSet, TEXT("the three compare console variables could not be set"));

		Settings.bOverrideCompareStateToTriggerRewind = false;
		Settings.bCompareStateToTriggerRewind = true;
		const bool bStateOffFalse = Settings.GetCompareStateToTriggerRewind(false);
		Settings.bCompareStateToTriggerRewind = false;
		const bool bStateOffTrue = Settings.GetCompareStateToTriggerRewind(true);
		Check(TEXT("U-SET-01.3"), !bStateOffFalse && bStateOffTrue,
			FString::Printf(TEXT("compare state, flag off: caller false gave %d and caller true gave %d, expected the caller's value both times"), bStateOffFalse, bStateOffTrue));
		Settings.bOverrideCompareStateToTriggerRewind = true;
		Settings.bCompareStateToTriggerRewind = true;
		const bool bStateOnTrue = Settings.GetCompareStateToTriggerRewind(false);
		Settings.bCompareStateToTriggerRewind = false;
		const bool bStateOnFalse = Settings.GetCompareStateToTriggerRewind(true);
		Check(TEXT("U-SET-01.4"), bStateOnTrue && !bStateOnFalse,
			FString::Printf(TEXT("compare state, flag on: stored true gave %d and stored false gave %d, expected the stored value both times"), bStateOnTrue, bStateOnFalse));

		Settings.bOverridebCompareStateToTriggerRewindIncludeSimProxies = false;
		Settings.bCompareStateToTriggerRewindIncludeSimProxies = true;
		const bool bProxiesOffFalse = Settings.GetCompareStateToTriggerRewindIncludeSimProxies(false);
		Settings.bCompareStateToTriggerRewindIncludeSimProxies = false;
		const bool bProxiesOffTrue = Settings.GetCompareStateToTriggerRewindIncludeSimProxies(true);
		Check(TEXT("U-SET-01.5"), !bProxiesOffFalse && bProxiesOffTrue,
			FString::Printf(TEXT("compare state for simulated proxies, flag off: caller false gave %d and caller true gave %d, expected the caller's value both times"), bProxiesOffFalse, bProxiesOffTrue));
		Settings.bOverridebCompareStateToTriggerRewindIncludeSimProxies = true;
		Settings.bCompareStateToTriggerRewindIncludeSimProxies = true;
		const bool bProxiesOnTrue = Settings.GetCompareStateToTriggerRewindIncludeSimProxies(false);
		Settings.bCompareStateToTriggerRewindIncludeSimProxies = false;
		const bool bProxiesOnFalse = Settings.GetCompareStateToTriggerRewindIncludeSimProxies(true);
		Check(TEXT("U-SET-01.6"), bProxiesOnTrue && !bProxiesOnFalse,
			FString::Printf(TEXT("compare state for simulated proxies, flag on: stored true gave %d and stored false gave %d, expected the stored value both times"), bProxiesOnTrue, bProxiesOnFalse));

		Settings.bOverrideCompareInputToTriggerRewind = false;
		Settings.bCompareInputToTriggerRewind = true;
		const bool bInputOffFalse = Settings.GetCompareInputToTriggerRewind(false);
		Settings.bCompareInputToTriggerRewind = false;
		const bool bInputOffTrue = Settings.GetCompareInputToTriggerRewind(true);
		Check(TEXT("U-SET-01.7"), !bInputOffFalse && bInputOffTrue,
			FString::Printf(TEXT("compare input, flag off: caller false gave %d and caller true gave %d, expected the caller's value both times"), bInputOffFalse, bInputOffTrue));
		Settings.bOverrideCompareInputToTriggerRewind = true;
		Settings.bCompareInputToTriggerRewind = true;
		const bool bInputOnTrue = Settings.GetCompareInputToTriggerRewind(false);
		Settings.bCompareInputToTriggerRewind = false;
		const bool bInputOnFalse = Settings.GetCompareInputToTriggerRewind(true);
		Check(TEXT("U-SET-01.8"), bInputOnTrue && !bInputOnFalse,
			FString::Printf(TEXT("compare input, flag on: stored true gave %d and stored false gave %d, expected the stored value both times"), bInputOnTrue, bInputOnFalse));
	});

	Case(TEXT("U-SET-01 Redundant inputs override.ByBehaviour"), [this]()
	{
		UWorld* World = SetUpServerWorld();
		UNetworkPhysicsSettingsDataAsset* Asset = NewSettingsAsset();
		const TStrongObjectPtr<UObject> AssetKeeper(Asset);
		FNetworkPhysicsSettingsData* Data = GetAssetSettings(Asset);
		if (World == nullptr || !Check(TEXT("U-SET-01.9"), Data != nullptr, TEXT("the settings data asset or its Settings property was not found through reflection")))
		{
			return;
		}
		CA_ASSUME(Data != nullptr);
		FNetworkPhysicsSettingsNetworkPhysicsComponent& Settings = Data->NetworkPhysicsComponentSettings;
		const int32 CVarValue = 5;
		const uint16 StoredValue = 9;
		Check(TEXT("U-SET-01.10"), Fixture.GetSettings().SetInt(TEXT("np2.Resim.RedundantInputs"), CVarValue), TEXT("np2.Resim.RedundantInputs could not be set"));

		Settings.RedundantInputs = StoredValue;
		Settings.bOverrideRedundantInputs = false;
		const int32 CountFlagOff = InitializeComponentAndReadInputCount(World, Asset);
		Settings.bOverrideRedundantInputs = true;
		const int32 CountFlagOn = InitializeComponentAndReadInputCount(World, Asset);
		LogValue(TEXT("InputCountFlagOff"), CountFlagOff);
		LogValue(TEXT("InputCountFlagOn"), CountFlagOn);
		Check(TEXT("U-SET-01.11"), CountFlagOff == CVarValue + 1,
			FString::Printf(TEXT("flag off: the component sends %d inputs, expected the console variable's %d redundant inputs plus one and not the stored %d"), CountFlagOff, CVarValue, StoredValue));
		Check(TEXT("U-SET-01.12"), CountFlagOn == StoredValue + 1,
			FString::Printf(TEXT("flag on: the component sends %d inputs, expected the stored %d redundant inputs plus one"), CountFlagOn, StoredValue));
	});

	Case(TEXT("U-SET-02 The physics thread copy of a data asset is taken once"), [this]()
	{
		UWorld* World = SetUpServerWorld();
		UNetworkPhysicsSettingsDataAsset* Asset = NewSettingsAsset();
		const TStrongObjectPtr<UObject> AssetKeeper(Asset);
		FNetworkPhysicsSettingsData* Data = GetAssetSettings(Asset);
		if (World == nullptr || !Check(TEXT("U-SET-02.1"), Data != nullptr, TEXT("the settings data asset or its Settings property was not found through reflection")))
		{
			return;
		}
		CA_ASSUME(Data != nullptr);
		const uint16 ValueAtRegistration = 4;
		const uint16 ValueAfterEdit = 7;
		Data->NetworkPhysicsComponentSettings.RedundantStates = ValueAtRegistration;

		AStaticMeshActor* Actor = SpawnMovableActor(*World, /*bWithMesh*/ true);
		const UNetworkPhysicsSettingsComponent* SettingsComponent = AddSettingsComponent(*Actor, Asset);
		const TSharedPtr<const FNetworkPhysicsSettingsData> CopyAtRegistration = SettingsComponent->GetSettings_Internal().Pin();
		Check(TEXT("U-SET-02.2"), CopyAtRegistration.IsValid() && CopyAtRegistration->NetworkPhysicsComponentSettings.RedundantStates == ValueAtRegistration
			&& SettingsComponent->GetSettings().NetworkPhysicsComponentSettings.RedundantStates == ValueAtRegistration,
			FString::Printf(TEXT("after registration the game thread reads %d and the physics thread copy holds %d, expected %d on both"), SettingsComponent->GetSettings().NetworkPhysicsComponentSettings.RedundantStates,
				CopyAtRegistration.IsValid() ? CopyAtRegistration->NetworkPhysicsComponentSettings.RedundantStates : -1, ValueAtRegistration));

		Data->NetworkPhysicsComponentSettings.RedundantStates = ValueAfterEdit;
		Check(TEXT("U-SET-02.3"), SettingsComponent->GetSettings().NetworkPhysicsComponentSettings.RedundantStates == ValueAfterEdit,
			FString::Printf(TEXT("after the asset edit the game thread reads %d, expected the edited %d"), SettingsComponent->GetSettings().NetworkPhysicsComponentSettings.RedundantStates, ValueAfterEdit));
		const TSharedPtr<const FNetworkPhysicsSettingsData> CopyAfterEdit = SettingsComponent->GetSettings_Internal().Pin();
		Check(TEXT("U-SET-02.4"), CopyAfterEdit == CopyAtRegistration && CopyAfterEdit.IsValid() && CopyAfterEdit->NetworkPhysicsComponentSettings.RedundantStates == ValueAtRegistration,
			FString::Printf(TEXT("after the asset edit the physics thread copy holds %d, expected the %d it was taken with"), CopyAfterEdit.IsValid() ? CopyAfterEdit->NetworkPhysicsComponentSettings.RedundantStates : -1, ValueAtRegistration));

		/** A second component on the same asset registers after the edit and shares the copy. */
		AStaticMeshActor* SecondActor = SpawnMovableActor(*World, /*bWithMesh*/ true);
		const UNetworkPhysicsSettingsComponent* SecondComponent = AddSettingsComponent(*SecondActor, Asset);
		const TSharedPtr<const FNetworkPhysicsSettingsData> SecondCopy = SecondComponent->GetSettings_Internal().Pin();
		Check(TEXT("U-SET-02.5"), SecondCopy == CopyAtRegistration && SecondCopy.IsValid() && SecondCopy->NetworkPhysicsComponentSettings.RedundantStates == ValueAtRegistration,
			FString::Printf(TEXT("a component registered after the edit got a physics thread copy holding %d, expected the one copy taken with %d"), SecondCopy.IsValid() ? SecondCopy->NetworkPhysicsComponentSettings.RedundantStates : -1, ValueAtRegistration));

		Fixture.TickFrames(3);
		bool bRead = false;
		const TSharedPtr<const FNetworkPhysicsSettingsData> OnPhysicsThread = ReadPhysicsThreadSettings(World, SettingsComponent, bRead);
		Check(TEXT("U-SET-02.6"), bRead && OnPhysicsThread == CopyAtRegistration && OnPhysicsThread.IsValid() && OnPhysicsThread->NetworkPhysicsComponentSettings.RedundantStates == ValueAtRegistration,
			FString::Printf(TEXT("the physics thread half holds %d (read %d), expected the copy taken with %d"), OnPhysicsThread.IsValid() ? OnPhysicsThread->NetworkPhysicsComponentSettings.RedundantStates : -1, bRead, ValueAtRegistration));
	});

	Case(TEXT("U-SET-03 SetSettingsDataAsset after initialization is refused"), [this]()
	{
		UWorld* World = SetUpServerWorld();
		UNetworkPhysicsSettingsDataAsset* FirstAsset = NewSettingsAsset();
		const TStrongObjectPtr<UObject> FirstAssetKeeper(FirstAsset);
		UNetworkPhysicsSettingsDataAsset* SecondAsset = NewSettingsAsset();
		const TStrongObjectPtr<UObject> SecondAssetKeeper(SecondAsset);
		if (World == nullptr || !Check(TEXT("U-SET-03.1"), FirstAsset != nullptr && SecondAsset != nullptr, TEXT("the settings data asset class was not found through reflection")))
		{
			return;
		}

		AStaticMeshActor* Actor = World->SpawnActorDeferred<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity);
		UNetworkPhysicsSettingsComponent* SettingsComponent = AddSettingsComponent(*Actor, nullptr);
		SettingsComponent->SetSettingsDataAsset(FirstAsset);
		Check(TEXT("U-SET-03.2"), !Actor->IsActorInitialized() && SettingsComponent->SettingsDataAsset == FirstAsset, TEXT("before the actor is initialized the asset was not taken"));

		Actor->FinishSpawning(FTransform::Identity);
		if (!Check(TEXT("U-SET-03.3"), Actor->IsActorInitialized(), TEXT("the actor is not initialized after it finished spawning")))
		{
			return;
		}

		const TSharedRef<FScriptErrorLog> Errors = MakeShared<FScriptErrorLog>();
		const FDelegateHandle Handle = FBlueprintCoreDelegates::OnScriptException.AddLambda([Errors](const UObject* ActiveObject, const FFrame& StackFrame, const FBlueprintExceptionInfo& Info)
		{
			if (Info.GetType() == EBlueprintExceptionType::UserRaisedError)
			{
				++Errors->NumUserRaisedErrors;
				Errors->LastUserRaisedError = Info.GetDescription().ToString();
			}
			else
			{
				++Errors->NumOtherExceptions;
			}
		});
		ON_SCOPE_EXIT
		{
			FBlueprintCoreDelegates::OnScriptException.Remove(Handle);
		};

		/** Called the way a script calls it: only a call with a script frame can carry a script error. */
		const FString ExpectedError = FString::Printf(TEXT("Can't set the settings data asset of %s after its actor is initialized."), *SettingsComponent->GetPathName());
		AddExpectedMessagePlain(TEXT("Can't set the settings data asset of"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		UFunction* Function = SettingsComponent->FindFunction(GET_FUNCTION_NAME_CHECKED(UNetworkPhysicsSettingsComponent, SetSettingsDataAsset));
		if (!Check(TEXT("U-SET-03.4"), Function != nullptr, TEXT("SetSettingsDataAsset is not a reflected function")))
		{
			return;
		}
		FSetSettingsDataAssetParams Params;
		Params.InSettingsDataAsset = SecondAsset;
		SettingsComponent->ProcessEvent(Function, &Params);
		Check(TEXT("U-SET-03.5"), SettingsComponent->SettingsDataAsset == FirstAsset, TEXT("a script call after initialization replaced the asset, expected a refusal"));
		Check(TEXT("U-SET-03.6"), Errors->NumUserRaisedErrors == 1 && Errors->NumOtherExceptions == 0 && Errors->LastUserRaisedError == ExpectedError,
			FString::Printf(TEXT("the script call raised %d script errors and %d other exceptions, the last error being '%s'; expected one error '%s'"), Errors->NumUserRaisedErrors, Errors->NumOtherExceptions, *Errors->LastUserRaisedError, *ExpectedError));

		SettingsComponent->SetSettingsDataAsset(SecondAsset);
		Check(TEXT("U-SET-03.7"), SettingsComponent->SettingsDataAsset == FirstAsset, TEXT("a native call after initialization replaced the asset, expected a refusal"));
	});

	Case(TEXT("U-SET-05 The deprecated threshold overwrites the resimulation position threshold"), [this]()
	{
		/** Char.: the overwrite happens whenever a physics settings object finishes initializing, which for the project's object is startup. */
		const float DeprecatedValue = 33.0f;
		const float ConfiguredValue = 5.0f;
		const TStrongObjectPtr<UPhysicsSettings> Template(NewObject<UPhysicsSettings>(GetTransientPackage()));
		Template->PhysicsPrediction.ResimulationErrorThreshold_DEPRECATED = DeprecatedValue;
		Template->PhysicsPrediction.ResimulationSettings.bEnableResimulationErrorPositionThreshold = false;
		Template->PhysicsPrediction.ResimulationSettings.ResimulationErrorPositionThreshold = ConfiguredValue;
		const TStrongObjectPtr<UPhysicsSettings> Overwritten(NewObject<UPhysicsSettings>(GetTransientPackage(), NAME_None, RF_NoFlags, Template.Get()));
		const FPhysicsReplicationResimulationSettings& OverwrittenSettings = Overwritten->PhysicsPrediction.ResimulationSettings;
		Check(TEXT("U-SET-05.1"), OverwrittenSettings.bEnableResimulationErrorPositionThreshold && OverwrittenSettings.ResimulationErrorPositionThreshold == DeprecatedValue,
			FString::Printf(TEXT("with the deprecated threshold at %g the position threshold is %g (enabled %d), pinned: %g and enabled"), DeprecatedValue, OverwrittenSettings.ResimulationErrorPositionThreshold, OverwrittenSettings.bEnableResimulationErrorPositionThreshold, DeprecatedValue));

		Template->PhysicsPrediction.ResimulationErrorThreshold_DEPRECATED = 0.0f;
		const TStrongObjectPtr<UPhysicsSettings> Kept(NewObject<UPhysicsSettings>(GetTransientPackage(), NAME_None, RF_NoFlags, Template.Get()));
		const FPhysicsReplicationResimulationSettings& KeptSettings = Kept->PhysicsPrediction.ResimulationSettings;
		Check(TEXT("U-SET-05.2"), !KeptSettings.bEnableResimulationErrorPositionThreshold && KeptSettings.ResimulationErrorPositionThreshold == ConfiguredValue,
			FString::Printf(TEXT("with the deprecated threshold at 0 the position threshold is %g (enabled %d), pinned: the configured %g and disabled"), KeptSettings.ResimulationErrorPositionThreshold, KeptSettings.bEnableResimulationErrorPositionThreshold, ConfiguredValue));

		const FPhysicsPredictionSettings& Project = UPhysicsSettings::Get()->PhysicsPrediction;
		LogValue(TEXT("ProjectDeprecatedThreshold"), Project.ResimulationErrorThreshold_DEPRECATED);
		LogValue(TEXT("ProjectPositionThreshold"), Project.ResimulationSettings.ResimulationErrorPositionThreshold);
		LogValue(TEXT("ProjectPositionThresholdEnabled"), Project.ResimulationSettings.bEnableResimulationErrorPositionThreshold ? 1.0 : 0.0);
	});

	Case(TEXT("U-SET-06 The asset reaches a root whose physics state is created late"), [this]()
	{
		UWorld* World = SetUpServerWorld();
		UNetworkPhysicsSettingsDataAsset* Asset = NewSettingsAsset();
		const TStrongObjectPtr<UObject> AssetKeeper(Asset);
		if (World == nullptr || !Check(TEXT("U-SET-06.1"), Asset != nullptr, TEXT("the settings data asset class was not found through reflection")))
		{
			return;
		}
		CA_ASSUME(Asset != nullptr);

		/** The measurement itself, on a root that has its physics state when the component registers. */
		AStaticMeshActor* EarlyActor = SpawnMovableActor(*World, /*bWithMesh*/ true);
		const UNetworkPhysicsSettingsComponent* EarlyComponent = AddSettingsComponent(*EarlyActor, Asset);
		const TSharedPtr<const FNetworkPhysicsSettingsData> AssetCopy = Asset->GetSettings_Internal().Pin();
		Fixture.TickFrames(3);
		bool bEarlyRead = false;
		const TSharedPtr<const FNetworkPhysicsSettingsData> EarlySettings = ReadPhysicsThreadSettings(World, EarlyComponent, bEarlyRead);
		Check(TEXT("U-SET-06.2"), bEarlyRead && AssetCopy.IsValid() && EarlySettings == AssetCopy,
			FString::Printf(TEXT("root with a physics state at registration: the physics thread half holds %s settings (read %d), expected the asset's copy"), EarlySettings.IsValid() ? TEXT("other") : TEXT("no"), bEarlyRead));

		AStaticMeshActor* LateActor = SpawnMovableActor(*World, /*bWithMesh*/ false);
		UStaticMeshComponent* LateMesh = LateActor->GetStaticMeshComponent();
		const bool bHadPhysicsObject = LateMesh->GetPhysicsObjectByName(NAME_None) != nullptr;
		const UNetworkPhysicsSettingsComponent* LateComponent = AddSettingsComponent(*LateActor, Asset);
		Fixture.TickFrames(2);
		LateMesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
		const bool bHasPhysicsObject = LateMesh->GetPhysicsObjectByName(NAME_None) != nullptr;
		if (!Check(TEXT("U-SET-06.3"), !bHadPhysicsObject && bHasPhysicsObject,
			FString::Printf(TEXT("the root had a physics object before its mesh was set (%d) or has none after (%d), so this is not the late case"), bHadPhysicsObject, bHasPhysicsObject)))
		{
			return;
		}
		Fixture.TickFrames(3);
		bool bLateRead = false;
		const TSharedPtr<const FNetworkPhysicsSettingsData> LateSettings = ReadPhysicsThreadSettings(World, LateComponent, bLateRead);
		Check(TEXT("U-SET-06.4"), bLateRead && LateSettings.IsValid() && LateSettings == AssetCopy,
			FString::Printf(TEXT("root whose physics state came after registration: the physics thread half holds %s settings (read %d), which is what it registers for the object; expected the asset's copy"), LateSettings.IsValid() ? TEXT("other") : TEXT("no"), bLateRead));
	});
}

UWorld* FNetPhysUnitSettingsSpec::SetUpServerWorld()
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(FNetPhysCaseContext())))
	{
		return nullptr;
	}
	return Fixture.GetServerWorld();
}

TSharedPtr<const FNetworkPhysicsSettingsData> FNetPhysUnitSettingsSpec::ReadPhysicsThreadSettings(UWorld* World, const UNetworkPhysicsSettingsComponent* Component, bool& bOutRead)
{
	using namespace UE::NetPhysics::Tests::Private::UnitSettings;

	bOutRead = false;
	FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
	const FNetworkPhysicsSettingsComponentAsync* PhysicsThreadHalf = Component ? Component->GetNetworkPhysicsSettings_Internal() : nullptr;
	if (Solver == nullptr || PhysicsThreadHalf == nullptr)
	{
		return nullptr;
	}
	const TSharedRef<FPhysicsThreadRead, ESPMode::ThreadSafe> Read = MakeShared<FPhysicsThreadRead, ESPMode::ThreadSafe>();
	Solver->EnqueueCommandImmediate([Read, PhysicsThreadHalf]()
	{
		Read->Settings = PhysicsThreadHalf->Settings_Internal;
		Read->bRead = true;
	});
	Fixture.TickFrames(1);
	bOutRead = Read->bRead;
	return Read->Settings;
}

int32 FNetPhysUnitSettingsSpec::InitializeComponentAndReadInputCount(UWorld* World, UNetworkPhysicsSettingsDataAsset* Asset)
{
	using namespace UE::NetPhysics::Tests::Private::UnitSettings;

	/** The component reads the settings when it initializes, which is when the deferred actor finishes spawning; nothing ticks before the read. */
	AStaticMeshActor* Actor = World->SpawnActorDeferred<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity);
	AddSettingsComponent(*Actor, Asset);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = NewObject<UNetworkPhysicsComponent>(Actor);
	Actor->AddInstanceComponent(NetworkPhysicsComponent);
	NetworkPhysicsComponent->RegisterComponent();
	Actor->FinishSpawning(FTransform::Identity);
	const int32 InputCount = NetworkPhysicsComponent->HasBeenInitialized() ? ReadInputsToNetworkOwner(*NetworkPhysicsComponent) : INDEX_NONE;
	Actor->Destroy();
	return InputCount;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
