// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ExternalSubsystemTraits.h"
#include "Mesh/MassRenderStateHelper.h"

#include "MassDecalRenderStateFragment.generated.h"

/**
 * Derived render state of one decal entity: holds an FMassDecalRenderStateHelper.
 *
 * Private on purpose: only the decal binding's setup builds it, from FMassDecalFragment and FMassDecalInstanceFragment.
 * Its own fragment type so a decal coexists with a mesh and a light on one entity.
 */
USTRUCT()
struct FMassDecalRenderStateFragment : public FMassRenderStateFragmentBase
{
	GENERATED_BODY()
};

template<>
struct TMassFragmentTraits<FMassDecalRenderStateFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/** The generic passes view every kind's fragment through the base type, so a derived fragment must add no members. */
static_assert(sizeof(FMassDecalRenderStateFragment) == sizeof(FMassRenderStateFragmentBase)
	, "FMassDecalRenderStateFragment must not add members to FMassRenderStateFragmentBase");
