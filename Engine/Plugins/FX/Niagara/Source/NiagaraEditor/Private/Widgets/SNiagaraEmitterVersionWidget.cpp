// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SNiagaraEmitterVersionWidget.h"

#include "AssetOperations/NiagaraEmitterAssetOperations.h"
#include "AssetToolsModule.h"
#include "Editor.h"
#include "NiagaraEmitter.h"
#include "NiagaraVersionMetaData.h"
#include "Subsystems/AssetEditorSubsystem.h"

#define LOCTEXT_NAMESPACE "NiagaraEmitterVersionWidget"

void SNiagaraEmitterVersionWidget::Construct(const FArguments& InArgs, UNiagaraEmitter* InEmitter, UNiagaraVersionMetaData* InMetadata, const FString& InBasePackageName)
{
	Emitter = InEmitter;
	SNiagaraVersionWidget::Construct(InArgs, InEmitter, InMetadata);
	BasePackageName = InBasePackageName;
}

UObject* SNiagaraEmitterVersionWidget::GetVersionedUObject() const
{
	return Emitter;
}

bool SNiagaraEmitterVersionWidget::CanExposeAssetVersion(const FGuid& Version) const
{
	FText Reason;
	return Emitter != nullptr && UE::Niagara::AssetOperations::CanExposeEmitterVersion(*Emitter, Version, Reason);
}

bool SNiagaraEmitterVersionWidget::CanDeleteAssetVersion(const FGuid& Version) const
{
	FText Reason;
	return Emitter != nullptr && UE::Niagara::AssetOperations::CanDeleteEmitterVersion(*Emitter, Version, Reason);
}

bool SNiagaraEmitterVersionWidget::EnableAssetVersioning()
{
	return Emitter != nullptr && UE::Niagara::AssetOperations::EnableEmitterVersioning(*Emitter, nullptr, false);
}

FGuid SNiagaraEmitterVersionWidget::AddAssetVersion(int32 Major, int32 Minor)
{
	return Emitter != nullptr ? UE::Niagara::AssetOperations::AddEmitterVersion(*Emitter, Major, Minor, FGuid(), nullptr, false) : FGuid();
}

bool SNiagaraEmitterVersionWidget::ExposeAssetVersion(const FGuid& Version)
{
	return Emitter != nullptr && UE::Niagara::AssetOperations::ExposeEmitterVersion(*Emitter, Version, nullptr, false);
}

bool SNiagaraEmitterVersionWidget::DeleteAssetVersion(const FGuid& Version)
{
	return Emitter != nullptr && UE::Niagara::AssetOperations::DeleteEmitterVersion(*Emitter, Version, nullptr, false);
}

FText SNiagaraEmitterVersionWidget::GetInfoHeaderText() const
{
	if (Emitter == nullptr)
	{
		return LOCTEXT("NiagaraManageVersionWrongAsset", "Versioning is not available for the selected asset type. Currently, Niagara only supports versioning for standalone emitter or script assets.\nYou probably see this window because you opened it in another asset and the editor remembers you choice of opened tabs.");
	}
	
	if (Emitter->IsVersioningEnabled())
	{
		return LOCTEXT("NiagaraManageVersionInfoHeader", "Here you can see and manage available emitter versions. Adding versions allows you to make changes without breaking existing child assets.\nThe exposed version is the one that users will see when adding the emitter to a system. If the exposed version has a higher major version than the one used in an asset, the user will see a prompt to upgrade to the new version.");	
	}
	return LOCTEXT("NiagaraManageVersionInfoHeaderDisabled", "Versioning is not yet enabled for this emitter. Enabling versioning allows you to make changes to a parent emitter without breaking existing usages from child emitters. But it also forces users to manually upgrade to new versions, as changes are no longer pushed out automatically.\n\nDo you want to enable versioning for this emitter? This will convert the current asset to version 1.0 and automatically exposes it.");
}

void SNiagaraEmitterVersionWidget::ExecuteSaveAsAssetAction(FNiagaraAssetVersion AssetVersion)
{
	FString Name;
	FString PackageName;
	FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools");
	AssetToolsModule.Get().CreateUniqueAssetName(BasePackageName, TEXT(""), PackageName, Name);
	
	UNiagaraEmitter* NewAssetEmitter = Cast<UNiagaraEmitter>(AssetToolsModule.Get().DuplicateAssetWithDialogAndTitle(Name, FPackageName::GetLongPackagePath(PackageName), Emitter, LOCTEXT("SaveVersionAsAssetTitle", "Create Emitter As")));
	if (NewAssetEmitter != nullptr)
	{
		NewAssetEmitter->SetUniqueEmitterName(NewAssetEmitter->GetName());
		NewAssetEmitter->DisableVersioning(AssetVersion.VersionGuid);
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(NewAssetEmitter);
	}
}

#undef LOCTEXT_NAMESPACE
