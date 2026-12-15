// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/TestAssetSandbox.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Curves/CurveFloat.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::TestAssetSandbox::Tests
{
	BEGIN_DEFINE_SPEC(
		FTestAssetSandboxSpec,
		"Editor.TestAssetSandbox",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		TUniquePtr<FTestAssetSandbox> Sandbox;

		/**
		 * Creates a curve asset in a package of its own under the sandbox.
		 *
		 * @return The curve, which the sandbox's folder holds.
		 */
		UCurveFloat* CreateCurve()
		{
			const FString PackageName =
				Sandbox->Folder() + TEXT("/") + FTestAssetSandbox::UniqueName(TEXT("Curve"));
			UPackage* Package = CreatePackage(*PackageName);
			UCurveFloat* Curve = NewObject<UCurveFloat>(
				Package, *FPackageName::GetShortName(PackageName), RF_Public | RF_Standalone);
			FAssetRegistryModule::AssetCreated(Curve);
			Package->MarkPackageDirty();
			return Curve;
		}

		/**
		 * Returns the asset registry's entries for a package.
		 *
		 * @param PackageName Long name of the package.
		 * @return The assets the registry lists in it.
		 */
		static TArray<FAssetData> GetRegisteredAssets(const FString& PackageName)
		{
			TArray<FAssetData> Assets;
			IAssetRegistry::GetChecked().GetAssetsByPackageName(FName(PackageName), Assets);
			return Assets;
		}
	END_DEFINE_SPEC(FTestAssetSandboxSpec)

	void FTestAssetSandboxSpec::Define()
	{
		BeforeEach([this]
		{
			Sandbox = MakeUnique<FTestAssetSandbox>(TEXT("TestAssetSandboxSpec"));
		});

		AfterEach([this]
		{
			Sandbox.Reset();
		});

		It(TEXT("deletes a saved asset that is no longer in memory without loading it"), [this]
		{
			FString PackageName;
			{
				UCurveFloat* Curve = CreateCurve();
				PackageName = Curve->GetPackage()->GetName();
				if (!TestTrue(TEXT("Saved"), Sandbox->SaveDirtyPackages()))
				{
					return;
				}
				Curve->ClearFlags(RF_Public | RF_Standalone);
			}
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			FString Filename;
			if (!TestNull(TEXT("Unloaded"), FindPackage(nullptr, *PackageName))
				|| !TestTrue(
					TEXT("OnDisk"), FPackageName::DoesPackageExist(PackageName, &Filename))
				|| !TestEqual(TEXT("Registered"), GetRegisteredAssets(PackageName).Num(), 1))
			{
				return;
			}
			int32 LoadCount = 0;
			const FDelegateHandle LoadHandle = FCoreUObjectDelegates::OnEndLoadPackage.AddLambda(
				[&LoadCount, &PackageName](const FEndLoadPackageContext& Context)
				{
					for (const UPackage* Package : Context.LoadedPackages)
					{
						if (Package && Package->GetName() == PackageName)
						{
							++LoadCount;
						}
					}
				});
			ON_SCOPE_EXIT
			{
				FCoreUObjectDelegates::OnEndLoadPackage.Remove(LoadHandle);
			};

			Sandbox.Reset();

			TestEqual(TEXT("Loads"), LoadCount, 0);
			TestFalse(TEXT("FileDeleted"), IFileManager::Get().FileExists(*Filename));
			TestEqual(TEXT("RegistryEntries"), GetRegisteredAssets(PackageName).Num(), 0);
		});

		It(TEXT("deletes an asset that is still in memory"), [this]
		{
			UCurveFloat* Curve = CreateCurve();
			const FString PackageName = Curve->GetPackage()->GetName();
			const TWeakObjectPtr<UCurveFloat> WeakCurve(Curve);

			Sandbox.Reset();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			TestFalse(TEXT("CurveCollected"), WeakCurve.IsValid());
			TestEqual(TEXT("RegistryEntries"), GetRegisteredAssets(PackageName).Num(), 0);
		});
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
