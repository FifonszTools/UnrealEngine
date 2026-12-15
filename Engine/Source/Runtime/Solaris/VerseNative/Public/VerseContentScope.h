// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "VerseVM/VVMContentScope.h"

#define UE_API VERSENATIVE_API

namespace verse
{

UE_API TSharedRef<FContentScope> MakeContentScope(const UObject* InstantiationOuter);

class FTransientContentScopeGuard
{
public:

	UE_API explicit FTransientContentScopeGuard(UObject* InInstantiationOuter);
	UE_API ~FTransientContentScopeGuard();

	FTransientContentScopeGuard(const FTransientContentScopeGuard&) = delete;
	FTransientContentScopeGuard& operator=(const FTransientContentScopeGuard&) = delete;

	const TSharedPtr<FContentScope>& GetScope() { return ContentScope; }

private:

	TSharedPtr<FContentScope> ContentScope;
	TOptional<FContentScopeGuard> ScopeGuard;
};

} // namespace verse

#undef UE_API
