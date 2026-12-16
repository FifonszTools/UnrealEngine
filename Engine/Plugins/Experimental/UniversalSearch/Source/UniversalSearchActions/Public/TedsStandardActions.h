// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/NameTypes.h"

/**
 * Actions registered by UActionSystem, each carried out by a TEDS operation system: UOpenOperationSystem, UBrowseOperationSystem,
 * UFocusOperationSystem, USelectOperationSystem and UDeletionOperationSystem. The code that knows each kind of data registers
 * operations there.
 */
namespace UE::Editor::DataStorage::Actions::Standard
{
	inline const FName Open = TEXT("Open");
	inline const FName Browse = TEXT("Browse");
	inline const FName Focus = TEXT("Focus");
	inline const FName Select = TEXT("Select");
	inline const FName Delete = TEXT("Delete");
}
