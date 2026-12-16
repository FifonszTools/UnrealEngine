// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "UI/UniversalSearchBuilder.h"
#include "UObject/GCObject.h"
#include "UObject/ObjectPtr.h"

#include "UniversalSearchModule.generated.h"

class FReferenceCollector;
class SWindow;
class UUniversalSearchProviderFactory;

UCLASS()
class USearchProviderContainer : public UObject
{
	GENERATED_BODY()

public:
	void Initialize();

	TArrayView<TObjectPtr<UUniversalSearchProviderFactory>> GetProviders();

private:
	UPROPERTY()
	TArray<TObjectPtr<UUniversalSearchProviderFactory>> SearchProviders;
};

class FUniversalSearchModule : public IModuleInterface, public FGCObject
{
public:
	~FUniversalSearchModule() override = default;

	//
	// IModuleInterface
	//

	void StartupModule() override;
	void ShutdownModule() override;

	
	//
	// FGCObject
	//
	
	void AddReferencedObjects(FReferenceCollector& Collector) override;
	FString GetReferencerName() const override;

	/** Opens the search palette, or closes it if it's open. Returns false if it couldn't be opened. */
	bool TogglePalette();

#if WITH_AUTOMATION_TESTS
	/** The providers created with the main frame, or null before it exists. */
	USearchProviderContainer* GetProvidersForTesting() const { return SearchProviders; }
#endif

private:
	void SetupMainWindowIntegrations(TSharedPtr<SWindow> ParentWindow, bool bIsRunningStartupDialog);

	TObjectPtr<USearchProviderContainer> SearchProviders;

	UE::UniversalSearch::UI::SUniversalSearchBuilder ToolbarIntegration;
	TUniquePtr<FAutoConsoleCommand> PaletteCommand;
	bool bInitialized{ false };
};
