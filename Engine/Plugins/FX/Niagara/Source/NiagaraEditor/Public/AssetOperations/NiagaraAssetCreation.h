// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"

#define UE_API NIAGARAEDITOR_API

class UNiagaraSystem;
class UNiagaraEmitter;
class UNiagaraScript;
enum class ENiagaraScriptUsage : uint8;

namespace UE::Niagara::AssetOperations
{
	/** Checks that a new asset can be created as PackagePath/AssetName: a valid, writable and unoccupied destination, by the same rules as the content browser. Returns false and an error otherwise. */
	UE_API bool ValidateNewAssetDestination(const FString& AssetName, const FString& PackagePath, FText& OutError);

	/** Creates and registers an unsaved system through AssetTools: a copy of Template, or a default system when Template is null. Compilation may still be pending. Returns null and an error for a Template that is not an asset, or an invalid or occupied destination. */
	UE_API UNiagaraSystem* CreateSystemAsset(const FString& AssetName, const FString& PackagePath, UNiagaraSystem* Template, FText& OutError);

	/**
	 * Creates and registers an unsaved emitter asset, without inserting it into a system, as the New Emitter dialog does: from Template, inheriting from it when it is inheritable and
	 * copying it otherwise, or from the editor's default empty emitter when Template is null. Returns null and an error for a Template that is not an asset, or an invalid or occupied destination.
	 */
	UE_API UNiagaraEmitter* CreateEmitterAsset(const FString& AssetName, const FString& PackagePath, UNiagaraEmitter* Template, FText& OutError);

	/**
	 * Creates and registers an unsaved module, dynamic input or function script asset as the content browser does, from the editor's default script for Usage. Returns null and an error for
	 * another usage, or an invalid or occupied destination.
	 */
	UE_API UNiagaraScript* CreateScriptAsset(const FString& AssetName, const FString& PackagePath, ENiagaraScriptUsage Usage, FText& OutError);
}

#undef UE_API
