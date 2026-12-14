// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassAssortedFragmentsTrait.h"
#include "MassEntityConfigAsset.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEntityConfigAssetRemoveTraitDirtyStateTest
	, "System.Mass.EntityConfigAsset.RemoveTraitDirtiesPackageOnlyOnRemoval"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEntityConfigAssetRemoveTraitDirtyStateTest::RunTest(const FString& Parameters)
{
	// the transient package cannot be dirtied, so the configs need a package of their own
	const FName PackageName = MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/MassEntityConfigAssetRemoveTraitTest"));
	UPackage* Package = CreatePackage(*PackageName.ToString());
	UMassEntityConfigAsset* Config = NewObject<UMassEntityConfigAsset>(Package, NAME_None, RF_Transactional);
	UClass* TraitClass = UMassAssortedFragmentsTrait::StaticClass();

	Package->SetDirtyFlag(false);
	TestFalse(TEXT("Removing a trait the config does not have reports nothing removed"), Config->RemoveTrait(TraitClass));
	TestFalse(TEXT("Removing a trait the config does not have leaves the package clean"), Package->IsDirty());

	// a parent that owns the trait: the child inherits it, and RemoveTrait acts on own traits only
	UMassEntityConfigAsset* Parent = NewObject<UMassEntityConfigAsset>(Package, NAME_None, RF_Transactional);
	Parent->AddTrait(TraitClass);
	Config->GetMutableConfig().SetParentAsset(*Parent);
	TestNotNull(TEXT("The config inherits the parent's trait"), Config->FindTrait(TraitClass, /*bExactMatch=*/true));

	Package->SetDirtyFlag(false);
	TestFalse(TEXT("Removing an inherited trait reports nothing removed"), Config->RemoveTrait(TraitClass));
	TestFalse(TEXT("Removing an inherited trait leaves the package clean"), Package->IsDirty());
	TestEqual(TEXT("The parent keeps its trait"), Parent->GetConfig().GetTraits().Num(), 1);

	// UMassEntityConfigAsset::AddTrait would hand back the parent's instance
	Config->GetMutableConfig().AddTrait(*NewObject<UMassEntityTraitBase>(Config, TraitClass, NAME_None, RF_Transactional));
	TestEqual(TEXT("The config owns a trait of its own"), Config->GetConfig().GetTraits().Num(), 1);

	Package->SetDirtyFlag(false);
	TestTrue(TEXT("Removing a trait the config owns reports the removal"), Config->RemoveTrait(TraitClass));
	TestTrue(TEXT("Removing a trait the config owns dirties the package"), Package->IsDirty());
	TestEqual(TEXT("The config's own trait is gone"), Config->GetConfig().GetTraits().Num(), 0);
	TestEqual(TEXT("The parent still has its trait"), Parent->GetConfig().GetTraits().Num(), 1);

	Package->SetDirtyFlag(false);
	return true;
}

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
