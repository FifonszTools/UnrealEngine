// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

class UToonProfile;

// What Engine's toon profile host forwards to the atlas when a UToonProfile changes or is destroyed.
namespace ToonProfile
{
	/** Queues an update of Profile's atlas slice from its current settings and invalidates path traced output. */
	void OnProfileChanged(const UToonProfile& Profile);

	/** Queues the removal of Profile's atlas slice. The render thread only compares the pointer, so Profile can be destroyed after the call. */
	void OnProfileDestroyed(const UToonProfile& Profile);
}
