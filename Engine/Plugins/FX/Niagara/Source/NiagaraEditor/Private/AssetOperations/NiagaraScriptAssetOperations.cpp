// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetOperations/NiagaraScriptAssetOperations.h"

#include "AssetOperations/NiagaraVersionAssetOperations.h"
#include "NiagaraScript.h"

namespace UE::Niagara::AssetOperations
{
	bool CanEnableScriptVersioning(const UNiagaraScript& Script, FText& OutReason)
	{
		return VersionAssetOperationsPrivate::CanEnableVersioning(Script, Script, OutReason);
	}

	bool EnableScriptVersioning(UNiagaraScript& Script, FText* OutReason, bool bShouldTransact)
	{
		return VersionAssetOperationsPrivate::EnableVersioning(Script, Script, OutReason, bShouldTransact);
	}

	bool CanAddScriptVersion(const UNiagaraScript& Script, int32 Major, int32 Minor, FText& OutReason)
	{
		return VersionAssetOperationsPrivate::CanAddVersion(Script, Script, Major, Minor, FGuid(), OutReason);
	}

	FGuid AddScriptVersion(UNiagaraScript& Script, int32 Major, int32 Minor, FText* OutReason, bool bShouldTransact)
	{
		return VersionAssetOperationsPrivate::AddVersion(Script, Script, Major, Minor, FGuid(), OutReason, bShouldTransact);
	}

	bool CanExposeScriptVersion(const UNiagaraScript& Script, const FGuid& Version, FText& OutReason)
	{
		return VersionAssetOperationsPrivate::CanExposeVersion(Script, Script, Version, OutReason);
	}

	bool ExposeScriptVersion(UNiagaraScript& Script, const FGuid& Version, FText* OutReason, bool bShouldTransact)
	{
		return VersionAssetOperationsPrivate::ExposeVersion(Script, Script, Version, OutReason, bShouldTransact);
	}

	bool CanDeleteScriptVersion(const UNiagaraScript& Script, const FGuid& Version, FText& OutReason)
	{
		return VersionAssetOperationsPrivate::CanDeleteVersion(Script, Script, Version, OutReason);
	}

	bool DeleteScriptVersion(UNiagaraScript& Script, const FGuid& Version, FText* OutReason, bool bShouldTransact)
	{
		return VersionAssetOperationsPrivate::DeleteVersion(Script, Script, Version, OutReason, bShouldTransact);
	}
}
