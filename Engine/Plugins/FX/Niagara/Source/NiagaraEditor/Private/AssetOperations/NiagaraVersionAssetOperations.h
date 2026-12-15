// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/Guid.h"

class FNiagaraVersionedObject;
class FText;
class UObject;

/** What the emitter and script version operations share. Asset and Versioned are the same emitter or script; Asset names it in reasons. */
namespace UE::Niagara::AssetOperations::VersionAssetOperationsPrivate
{
	bool CanEnableVersioning(const UObject& Asset, const FNiagaraVersionedObject& Versioned, FText& OutReason);
	bool EnableVersioning(const UObject& Asset, FNiagaraVersionedObject& Versioned, FText* OutReason, bool bShouldTransact);
	bool CanAddVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, int32 Major, int32 Minor, const FGuid& VersionId, FText& OutReason);
	FGuid AddVersion(const UObject& Asset, FNiagaraVersionedObject& Versioned, int32 Major, int32 Minor, const FGuid& VersionId, FText* OutReason, bool bShouldTransact);
	bool CanExposeVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, const FGuid& Version, FText& OutReason);
	bool ExposeVersion(const UObject& Asset, FNiagaraVersionedObject& Versioned, const FGuid& Version, FText* OutReason, bool bShouldTransact);
	bool CanDeleteVersion(const UObject& Asset, const FNiagaraVersionedObject& Versioned, const FGuid& Version, FText& OutReason);
	bool DeleteVersion(const UObject& Asset, FNiagaraVersionedObject& Versioned, const FGuid& Version, FText* OutReason, bool bShouldTransact);
}
