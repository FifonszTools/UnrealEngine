// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/Guid.h"

class FText;
class UNiagaraScript;

namespace UE::Niagara::AssetOperations
{
	/** Whether EnableScriptVersioning would turn versioning on for Script: one without it. */
	bool CanEnableScriptVersioning(const UNiagaraScript& Script, FText& OutReason);

	/** Turns versioning on, exposing the script's only version, 1.0. False, with nothing changed and OutReason saying why, when CanEnableScriptVersioning refuses it. */
	bool EnableScriptVersioning(UNiagaraScript& Script, FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether AddScriptVersion would add Major.Minor: versioning must be on, Major at least 1, and the version neither 1.0 nor one the script has. */
	bool CanAddScriptVersion(const UNiagaraScript& Script, int32 Major, int32 Minor, FText& OutReason);

	/** Adds version Major.Minor as a copy of the latest version before it, without exposing it, and returns its id. Invalid, with nothing changed and OutReason saying why, when CanAddScriptVersion refuses it. */
	FGuid AddScriptVersion(UNiagaraScript& Script, int32 Major, int32 Minor, FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether ExposeScriptVersion would expose Version: one of the script's, other than the exposed one, with versioning on. */
	bool CanExposeScriptVersion(const UNiagaraScript& Script, const FGuid& Version, FText& OutReason);

	/** Exposes Version, the one a new call uses, and shows it in the version selector. False, with nothing changed and OutReason saying why, when CanExposeScriptVersion refuses it. */
	bool ExposeScriptVersion(UNiagaraScript& Script, const FGuid& Version, FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether DeleteScriptVersion would delete Version: one of the script's other than 1.0 and the exposed one. */
	bool CanDeleteScriptVersion(const UNiagaraScript& Script, const FGuid& Version, FText& OutReason);

	/** Deletes Version and its data; what still calls it is left to the script's version fix-ups. False, with nothing changed and OutReason saying why, when CanDeleteScriptVersion refuses it. */
	bool DeleteScriptVersion(UNiagaraScript& Script, const FGuid& Version, FText* OutReason = nullptr, bool bShouldTransact = true);
}
