// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Math/NumericLimits.h"

#include COMPILED_PLATFORM_HEADER(PlatformAffinity.h) // IWYU pragma: export

class FPlatformAffinity : public FPlatformAffinityBase
{
public:
	/*
	* Sets the new affinity mask used for the audio render threads
	* @note It only takes effect for new audio render threads
	*/
	static CORE_API void SetAudioRenderThreadMask(const uint64 InNewValue);

	/*
	* Returns the affinity mask used for the audio render threads
	*/
	static const CORE_API uint64 GetAudioRenderThreadMask();
};

struct FThreadAffinity
{
	/** Value of ProcessorGroup for a thread that is not bound to a processor group. */
	static constexpr uint16 AnyProcessorGroup = MAX_uint16;

	/**
	 * Logical processors that the thread can run on, as a mask relative to its processor group.
	 * A mask therefore confines the thread to one group. Only the no-affinity mask leaves it unrestricted.
	 */
	uint64 ThreadAffinityMask = FPlatformAffinity::GetNoAffinityMask();

	/**
	 * Index of the processor group to bind the thread to, which only means anything on a platform that has
	 * processor groups, such as Windows on a machine with more than 64 logical processors.
	 *
	 * AnyProcessorGroup leaves the choice of group to the OS, and the mask applies to the group that the
	 * thread is in. A thread that is in any group with no mask can run in every group if the OS allows
	 * a thread to span groups, and stays within the group that the OS placed it in otherwise.
	 *
	 * An index binds the thread to that group even with no mask.
	 */
	uint16 ProcessorGroup = AnyProcessorGroup;
};
