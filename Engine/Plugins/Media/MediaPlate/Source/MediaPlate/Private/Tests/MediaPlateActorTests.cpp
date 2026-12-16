// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MediaPlate.h"
#include "MediaPlateComponent.h"
#include "MediaPlateModule.h"
#include "MediaTexture.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"

namespace UE::MediaPlate::ActorTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	const TCHAR* DefaultMaterialPath = TEXT("/MediaPlate/M_MediaPlate_Opaque");

	/** A game world with one media plate actor in it, destroyed when the scope ends. */
	struct FActorWorld
	{
		UWorld* World = nullptr;
		AMediaPlate* Plate = nullptr;
		UMaterial* DefaultMaterial = nullptr;

		explicit FActorWorld(FAutomationTestBase& InTest)
		{
			if (!GEngine || !GEditor)
			{
				InTest.AddError(TEXT("These tests need the editor engine."));
				return;
			}
			// Without shader compilation the plate material reports no texture parameters; that is not what these tests check.
			InTest.AddExpectedMessagePlain(TEXT("doesn't have any texture parameters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			DefaultMaterial = LoadObject<UMaterial>(nullptr, DefaultMaterialPath);
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			Plate = World->SpawnActor<AMediaPlate>();
			if (!Plate || !Plate->StaticMeshComponent || !Plate->MediaPlateComponent || !DefaultMaterial)
			{
				InTest.AddError(TEXT("Could not spawn a media plate with its components and default material."));
				Plate = nullptr;
			}
		}

		~FActorWorld()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}

		/** A material instance constant whose parent is the plate's default material (not a dynamic instance). */
		UMaterialInstanceConstant* MakeConstantInstance() const
		{
			UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(GetTransientPackage());
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(DefaultMaterial);
			return Instance;
		}
	};
}

// A dynamic material with several "MediaTexture*" parameters gets one plate texture per parameter, in index order.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateActorDynamicMaterialTexturesTest, "Media.Plate.Contract.Actor.DynamicMaterialGetsOneTexturePerParameter", UE::MediaPlate::ActorTests::TestFlags)
bool FMediaPlateActorDynamicMaterialTexturesTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::ActorTests::FActorWorld Scene(*this);
	if (!Scene.Plate)
	{
		return false;
	}
	AMediaPlate* Plate = Scene.Plate;
	UMediaPlateComponent* Component = Plate->MediaPlateComponent;

	UMaterialInstanceDynamic* Dynamic = UMaterialInstanceDynamic::Create(Scene.DefaultMaterial, GetTransientPackage());
	// Three parameters that start with the media texture name, and one that does not.
	Dynamic->SetTextureParameterValue(TEXT("MediaTexture"), nullptr);
	Dynamic->SetTextureParameterValue(TEXT("MediaTexture1"), nullptr);
	Dynamic->SetTextureParameterValue(TEXT("MediaTexture2"), nullptr);
	Dynamic->SetTextureParameterValue(TEXT("OtherTexture"), nullptr);

	Plate->ApplyMaterial(Dynamic);

	TestTrue(TEXT("The dynamic material is used as is on the mesh"), Plate->GetCurrentMaterial() == Dynamic);
	TestTrue(TEXT("The dynamic material is remembered as the last material"), Plate->GetLastMaterial() == Dynamic);
	UTexture* Bound[3] = { nullptr, nullptr, nullptr };
	TestTrue(TEXT("MediaTexture is set"), Dynamic->GetTextureParameterValue(FMaterialParameterInfo(TEXT("MediaTexture")), Bound[0]));
	TestTrue(TEXT("MediaTexture1 is set"), Dynamic->GetTextureParameterValue(FMaterialParameterInfo(TEXT("MediaTexture1")), Bound[1]));
	TestTrue(TEXT("MediaTexture2 is set"), Dynamic->GetTextureParameterValue(FMaterialParameterInfo(TEXT("MediaTexture2")), Bound[2]));
	for (int32 Index = 0; Index < 3; ++Index)
	{
		UMediaTexture* Expected = Component->GetMediaTexture(Index);
		if (!Expected)
		{
			AddError(FString::Printf(TEXT("The test setup failed: the plate has no media texture %d"), Index));
			return false;
		}
		TestTrue(*FString::Printf(TEXT("Parameter %d holds plate media texture %d"), Index, Index), Bound[Index] == Expected);
	}
	TestTrue(TEXT("Each parameter gets its own texture"), Bound[0] != Bound[1] && Bound[1] != Bound[2] && Bound[0] != Bound[2]);
	UTexture* Other = nullptr;
	Dynamic->GetTextureParameterValue(FMaterialParameterInfo(TEXT("OtherTexture")), Other);
	TestNull(TEXT("A parameter with another name is left alone"), Other);
	return true;
}

// A constant material instance is not edited: the plate puts a new dynamic instance of it on the mesh.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateActorConstantInstanceTest, "Media.Plate.Contract.Actor.ConstantInstanceIsWrappedInDynamicInstance", UE::MediaPlate::ActorTests::TestFlags)
bool FMediaPlateActorConstantInstanceTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::ActorTests::FActorWorld Scene(*this);
	if (!Scene.Plate)
	{
		return false;
	}
	AMediaPlate* Plate = Scene.Plate;
	UMaterialInstanceConstant* Constant = Scene.MakeConstantInstance();

	Plate->ApplyMaterial(Constant);

	UMaterialInstanceDynamic* OnMesh = Cast<UMaterialInstanceDynamic>(Plate->GetCurrentMaterial());
	if (!TestNotNull(TEXT("The mesh gets a dynamic material instance"), OnMesh))
	{
		return false;
	}
	TestTrue(TEXT("The dynamic instance's parent is the constant instance"), OnMesh->Parent == Constant);
	TestTrue(TEXT("The dynamic instance is remembered as the last material"), Plate->GetLastMaterial() == OnMesh);
	UTexture* Bound = nullptr;
	TestTrue(TEXT("MediaTexture is set on the dynamic instance"), OnMesh->GetTextureParameterValue(FMaterialParameterInfo(TEXT("MediaTexture")), Bound));
	TestTrue(TEXT("MediaTexture holds the plate's first media texture"), Bound == Plate->MediaPlateComponent->GetMediaTexture(0));
	TestEqual(TEXT("The constant instance itself is not edited"), Constant->TextureParameterValues.Num(), 0);
	return true;
}

// A listener of OnMediaPlateApplyMaterial that refuses the change keeps the material on the mesh as it is.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateActorApplyVetoTest, "Media.Plate.Contract.Actor.ApplyMaterialListenerCanRefuseTheChange", UE::MediaPlate::ActorTests::TestFlags)
bool FMediaPlateActorApplyVetoTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::ActorTests::FActorWorld Scene(*this);
	FMediaPlateModule* Module = FModuleManager::GetModulePtr<FMediaPlateModule>("MediaPlate");
	if (!Scene.Plate || !Module)
	{
		AddError(TEXT("The test setup failed: no media plate or no media plate module"));
		return false;
	}
	AMediaPlate* Plate = Scene.Plate;
	UMaterialInterface* Before = Plate->GetCurrentMaterial();
	UMaterialInstanceConstant* Constant = Scene.MakeConstantInstance();

	int32 NumCalls = 0;
	UMaterialInterface* SeenMaterial = nullptr;
	AMediaPlate* SeenPlate = nullptr;
	const FDelegateHandle Handle = Module->OnMediaPlateApplyMaterial.AddLambda(
		[&NumCalls, &SeenMaterial, &SeenPlate](UMaterialInterface* InMaterial, AMediaPlate* InPlate, bool& bOutCanModify)
		{
			++NumCalls;
			SeenMaterial = InMaterial;
			SeenPlate = InPlate;
			bOutCanModify = false;
		});
	ON_SCOPE_EXIT
	{
		Module->OnMediaPlateApplyMaterial.Remove(Handle);
	};

	Plate->ApplyMaterial(Constant);

	TestEqual(TEXT("The listener is asked once"), NumCalls, 1);
	TestTrue(TEXT("The listener sees the material"), SeenMaterial == Constant);
	TestTrue(TEXT("The listener sees the plate"), SeenPlate == Plate);
	TestTrue(TEXT("The mesh material is not changed"), Plate->GetCurrentMaterial() == Before);
	TestTrue(TEXT("The refused material is still remembered as the last material"), Plate->GetLastMaterial() == Constant);
	return true;
}

// Overlay materials: a dynamic instance is used as is, a constant instance is wrapped, a base material gets a new "MI_" constant instance.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateActorOverlayMaterialTest, "Media.Plate.Contract.Actor.OverlayMaterialIsPreparedByKind", UE::MediaPlate::ActorTests::TestFlags)
bool FMediaPlateActorOverlayMaterialTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::ActorTests::FActorWorld Scene(*this);
	if (!Scene.Plate)
	{
		return false;
	}
	AMediaPlate* Plate = Scene.Plate;

	// Dynamic instance.
	UMaterialInstanceDynamic* Dynamic = UMaterialInstanceDynamic::Create(Scene.DefaultMaterial, GetTransientPackage());
	Dynamic->SetTextureParameterValue(TEXT("MediaTexture"), nullptr);
	Plate->ApplyOverlayMaterial(Dynamic);
	TestTrue(TEXT("A dynamic overlay is used as is"), Plate->GetCurrentOverlayMaterial() == Dynamic);
	UTexture* Bound = nullptr;
	Dynamic->GetTextureParameterValue(FMaterialParameterInfo(TEXT("MediaTexture")), Bound);
	TestTrue(TEXT("The dynamic overlay shows the plate's media texture"), Bound != nullptr && Bound == Plate->MediaPlateComponent->GetMediaTexture(0));

	// Constant instance.
	UMaterialInstanceConstant* Constant = Scene.MakeConstantInstance();
	Plate->ApplyOverlayMaterial(Constant);
	UMaterialInstanceDynamic* Wrapped = Cast<UMaterialInstanceDynamic>(Plate->GetCurrentOverlayMaterial());
	if (TestNotNull(TEXT("A constant overlay is replaced by a dynamic instance"), Wrapped))
	{
		TestTrue(TEXT("The wrapper's parent is the constant instance"), Wrapped->Parent == Constant);
		TestTrue(TEXT("The wrapper is a new object"), Wrapped != Dynamic);
	}

	// Base material.
	Plate->ApplyOverlayMaterial(Scene.DefaultMaterial);
	UMaterialInstanceConstant* Created = Cast<UMaterialInstanceConstant>(Plate->GetCurrentOverlayMaterial());
	if (TestNotNull(TEXT("A base overlay material gets a constant instance"), Created))
	{
		TestTrue(TEXT("The new instance's parent is the base material"), Created->Parent == Scene.DefaultMaterial);
		TestTrue(TEXT("The new instance's name replaces M_ by MI_"), Created->GetName().StartsWith(TEXT("MI_MediaPlate_Opaque")));
		TestTrue(TEXT("The new instance belongs to the static mesh component"), Created->GetOuter() == Plate->StaticMeshComponent);
	}
	TestTrue(TEXT("The base material is not used directly"), Plate->GetCurrentOverlayMaterial() != Scene.DefaultMaterial);
	return true;
}

// After the user edits the mesh materials, ApplyCurrentMaterial prepares the new ones once and leaves prepared ones alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateActorApplyCurrentMaterialTest, "Media.Plate.Contract.Actor.MeshMaterialEditIsPreparedOnce", UE::MediaPlate::ActorTests::TestFlags)
bool FMediaPlateActorApplyCurrentMaterialTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::ActorTests::FActorWorld Scene(*this);
	if (!Scene.Plate)
	{
		return false;
	}
	AMediaPlate* Plate = Scene.Plate;
	UStaticMeshComponent* Mesh = Plate->StaticMeshComponent;

	UMaterialInterface* Prepared = Plate->GetCurrentMaterial();
	Plate->ApplyCurrentMaterial();
	TestTrue(TEXT("An already prepared material is left alone"), Plate->GetCurrentMaterial() == Prepared);

	UMaterialInstanceConstant* Constant = Scene.MakeConstantInstance();
	UMaterialInstanceConstant* OverlayConstant = Scene.MakeConstantInstance();
	Mesh->SetMaterial(0, Constant);
	Mesh->SetOverlayMaterial(OverlayConstant);

	// This is what the static mesh component edit callback calls.
	Plate->OnStaticMeshChange();

	UMaterialInstanceDynamic* MaterialMID = Cast<UMaterialInstanceDynamic>(Plate->GetCurrentMaterial());
	UMaterialInstanceDynamic* OverlayMID = Cast<UMaterialInstanceDynamic>(Plate->GetCurrentOverlayMaterial());
	if (!TestNotNull(TEXT("The edited material is replaced by a dynamic instance"), MaterialMID)
		|| !TestNotNull(TEXT("The edited overlay is replaced by a dynamic instance"), OverlayMID))
	{
		return false;
	}
	TestTrue(TEXT("The material's parent is the user's material"), MaterialMID->Parent == Constant);
	TestTrue(TEXT("The overlay's parent is the user's overlay"), OverlayMID->Parent == OverlayConstant);

	Plate->ApplyCurrentMaterial();
	TestTrue(TEXT("A second call keeps the same material"), Plate->GetCurrentMaterial() == MaterialMID);
	TestTrue(TEXT("A second call keeps the same overlay"), Plate->GetCurrentOverlayMaterial() == OverlayMID);
	TestFalse(TEXT("The mesh edit does not turn on holdout composite"), Plate->IsHoldoutCompositeEnabled());
	return true;
}

// A material slot that was overridden with nothing (for example after a Sequencer spawnable conversion) gets the default plate material back on registration.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaPlateActorEmptyOverrideTest, "Media.Plate.Contract.Actor.EmptyMaterialOverrideFallsBackToDefault", UE::MediaPlate::ActorTests::TestFlags)
bool FMediaPlateActorEmptyOverrideTest::RunTest(const FString& Parameters)
{
	UE::MediaPlate::ActorTests::FActorWorld Scene(*this);
	if (!Scene.Plate)
	{
		return false;
	}
	AMediaPlate* Plate = Scene.Plate;
	UStaticMeshComponent* Mesh = Plate->StaticMeshComponent;

	Mesh->SetMaterial(0, nullptr);
	if (!TestTrue(TEXT("Setup: the override slot is empty"), Mesh->GetNumOverrideMaterials() > 0 && Mesh->OverrideMaterials[0] == nullptr))
	{
		return false;
	}

	Plate->ReregisterAllComponents();

	TestTrue(TEXT("The override slot is filled again"), Mesh->GetNumOverrideMaterials() > 0 && Mesh->OverrideMaterials[0] != nullptr);
	UMaterialInterface* Current = Plate->GetCurrentMaterial();
	TestTrue(TEXT("The new material is based on the default plate material"), Current != nullptr && Current->GetMaterial() == Scene.DefaultMaterial);
	TestNull(TEXT("The overlay material is reset"), Plate->GetCurrentOverlayMaterial());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
