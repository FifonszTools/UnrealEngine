// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3Editor.h"

#include "DNA3Asset.h"
#include "DNA3AssetDetails.h"
#include "DNA3CoordinateSystem.h"
#include "DNA3CoordinateSystemCustomization.h"
#include "DNA3PerPlatformEnumCustomization.h"

#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"

DEFINE_LOG_CATEGORY(LogDNA3Editor);

void FDNA3Editor::StartupModule()
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	PropertyModule.RegisterCustomClassLayout(
		UDNA3Asset::StaticClass()->GetFName(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FDNA3AssetDetails::MakeInstance));
	PropertyModule.RegisterCustomPropertyTypeLayout(
		FDNA3CoordinateSystem::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FDNA3CoordinateSystemCustomization::MakeInstance));
	for (const FDNA3PerPlatformEnum& Setting : UE::DNA3Editor::PerPlatformEnums())
	{
		PropertyModule.RegisterCustomPropertyTypeLayout(Setting.Struct->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([Setting]() { return UE::DNA3Editor::MakePerPlatformEnumCustomization(Setting); }));
	}
}

void FDNA3Editor::ShutdownModule()
{
	// At exit the object system is purged ahead of module unload: the cached class and struct pointers are freed by then.
	if (UObjectInitialized() && !IsEngineExitRequested() && FModuleManager::Get().IsModuleLoaded("PropertyEditor"))
	{
		FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
		PropertyModule.UnregisterCustomClassLayout(UDNA3Asset::StaticClass()->GetFName());
		PropertyModule.UnregisterCustomPropertyTypeLayout(FDNA3CoordinateSystem::StaticStruct()->GetFName());
		for (const FDNA3PerPlatformEnum& Setting : UE::DNA3Editor::PerPlatformEnums())
		{
			PropertyModule.UnregisterCustomPropertyTypeLayout(Setting.Struct->GetFName());
		}
	}
}

IMPLEMENT_MODULE(FDNA3Editor, DNA3Editor)
