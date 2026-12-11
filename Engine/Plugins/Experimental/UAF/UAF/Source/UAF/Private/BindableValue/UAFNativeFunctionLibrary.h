// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/CoreMiscDefines.h"

namespace UE::UAF::Private
{
	// Registers and unregisters the native functions the UAF module provides.
	void RegisterNativeFunctionLibrary();
	void UnregisterNativeFunctionLibrary();

	// Registers and unregisters the RigVM section: the pure, stateless units of the RigVM registry. Needs every RigVM struct registered.
	void RegisterRigVMNativeFunctions();
	void UnregisterRigVMNativeFunctions();

#if WITH_EDITORONLY_DATA
	// Starts and stops letting a broken field path resolve again after objects are reinstanced.
	void RegisterFieldPathInvalidation();
	void UnregisterFieldPathInvalidation();
#endif
}
