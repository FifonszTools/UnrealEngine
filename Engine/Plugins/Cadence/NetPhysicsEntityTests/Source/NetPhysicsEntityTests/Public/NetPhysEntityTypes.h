// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Component.h"
#include "MeshEntityComponent.h"
#include "MeshPart.h"
#include "MeshPartPhysicsAssociation.h"

#include "NetPhysicsEntityTests.net_phys_box_part.gen.h"
#include "NetPhysicsEntityTests.net_phys_box_mesh_component.gen.h"

/** The native halves of the Verse classes the Entity host builds its bodies from. */
namespace verse
{

class net_phys_box_part : public mesh_part
{
	NET_PHYS_BOX_PART_BODY();
};

class net_phys_box_mesh_component : public mesh_component
{
	NET_PHYS_BOX_MESH_COMPONENT_BODY();

public:
	TVal<TNonNullPtr<verse::net_phys_box_part>> Body{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
};

} // namespace verse
