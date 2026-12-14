// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

class UObject;

namespace UE::MTF::Private
{
	struct FMTFLocalStateChannels;

	// Around a direct (non-proxy) op call, in the op macro stubs and the role dispatchers. On an InProcess role, SetStateChannel and ClearStateChannel inside the op use that role's
	// channel set, and when the outermost op of the role returns, its reply channels are snapshotted into the role's buffers (the InProcess op reply).
	// Does nothing on workers (a remote op scope is active, or the object has no InProcess role).
	class FMTFLocalOpScope
	{
	public:
		// RoleOrHandler: the role, or an op handler owned by the role.
		MODULARTESTFRAMEWORK_API explicit FMTFLocalOpScope(UObject* RoleOrHandler);
		MODULARTESTFRAMEWORK_API ~FMTFLocalOpScope();

		FMTFLocalOpScope(const FMTFLocalOpScope&) = delete;
		FMTFLocalOpScope& operator=(const FMTFLocalOpScope&) = delete;

		// SkipReplySnapshot / ReplyOlderSnapshotsOnly called in this op or an op it calls on the same role: set on the role's outermost op, they apply to its reply only. Game thread.
		bool bSkipReplySnapshot = false;
		bool bReplyOlderOnly = false;

	private:
		FMTFLocalStateChannels* Owner = nullptr;
		FMTFLocalStateChannels* PreviousOwner = nullptr;
		// The role's outermost op scope before this one became it (an op a wait tick calls), restored when this one ends.
		FMTFLocalOpScope* PreviousOutermostScope = nullptr;
	};
}
