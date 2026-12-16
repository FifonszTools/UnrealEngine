// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreGlobals.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "SoundContainer.h"
#include "SoundContainerCustomization.h"
#include "SoundContainerEditorStyle.h"
#include "SoundWaveLaneDataCache.h"
#include "UObject/UObjectBase.h"

namespace UE::SoundContainer::Editor
{
	class FModule : public IModuleInterface
	{
	public:
		virtual void StartupModule() override
		{
			StyleSet = MakeShared<FSlateStyle>();
			WaveformLaneDataCache = MakeUnique<FSoundWaveLaneDataCache>();

			// Every FSoundContainer a details panel shows whole takes the container's layout.
			FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
			PropertyModule.RegisterCustomPropertyTypeLayout(
				FSoundContainer::StaticStruct()->GetFName(),
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FSoundContainerCustomization::MakeInstance));
		}

		virtual void ShutdownModule() override
		{
			// If UObjects are shut down or the engine is exiting, then the layout is left registered, since the property editor
			// and the struct go away with the process.
			if (FModuleManager::Get().IsModuleLoaded("PropertyEditor") && UObjectInitialized() && !IsEngineExitRequested())
			{
				FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
				PropertyModule.UnregisterCustomPropertyTypeLayout(FSoundContainer::StaticStruct()->GetFName());

				// Open details views drop the customization this module made, now that none is registered, before its code unloads.
				PropertyModule.NotifyCustomizationModuleChanged();
			}

			WaveformLaneDataCache.Reset();
			StyleSet.Reset();
		}

	private:
		TSharedPtr<FSlateStyleSet> StyleSet;
		TUniquePtr<FSoundWaveLaneDataCache> WaveformLaneDataCache;
	};
} // namespace UE::SoundContainer::Editor

IMPLEMENT_MODULE(UE::SoundContainer::Editor::FModule, SoundContainerEditor);
