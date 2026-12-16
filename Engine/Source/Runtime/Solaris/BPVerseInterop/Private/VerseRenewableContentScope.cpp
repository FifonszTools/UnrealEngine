// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRenewableContentScope.h"

#include "VerseContentScope.h"

namespace Verse
{
	const TSharedRef<verse::FContentScope>& FRenewableContentScope::Get(const UObject* Outer)
	{
		if (!Scope.IsSet() || !Scope.GetValue()->ShouldExecuteCodeWithThisScope())
		{
			Scope.Emplace(verse::MakeContentScope(Outer));
		}
		return Scope.GetValue();
	}
}
