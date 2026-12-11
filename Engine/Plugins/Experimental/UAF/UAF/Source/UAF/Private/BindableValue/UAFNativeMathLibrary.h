// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

namespace UE::UAF::Private
{
	// Registers and unregisters the Native section's math functions, such as Min, Lerp and Dot.
	void RegisterNativeMathLibrary();
	void UnregisterNativeMathLibrary();
}
