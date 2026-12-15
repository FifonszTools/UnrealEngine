// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"

class UNiagaraGraph;
struct FEdGraphEditAction;

namespace UE::Niagara::AssetOperations
{
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnGraphChanged, const UNiagaraGraph&, const FEdGraphEditAction&);

	/** Published by Niagara graph notifications; listeners filter against their current graphs. */
	FOnGraphChanged& OnGraphChanged();
}
