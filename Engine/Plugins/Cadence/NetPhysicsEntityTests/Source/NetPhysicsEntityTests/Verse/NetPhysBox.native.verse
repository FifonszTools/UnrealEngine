# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Assets }
using { /Verse.org/Native }
using { /Verse.org/SceneGraph }
using { /Verse.org/Simulation }

# The one part of the box mesh: collidable, and dynamic when a case asks for it.
@hide_in_editor
@experimental
@available{MinUploadedAtFNVersion := 4100}
net_phys_box_part<native><epic_internal> := class<epic_internal>(mesh_part, has_dynamics, has_collision, has_ue_physics_properties): # Temp: Until virtual_class
# The body of the Entity host: a box mesh whose part can be made dynamic.
@hide_in_editor
@experimental
@available{MinUploadedAtFNVersion := 4100}
net_phys_box_mesh_component<native><epic_internal> := class<final_super><epic_internal>(mesh_component):
    Mesh<override>:mesh = MakeAsset(mesh, "/VerseEngineAssets/Cube.Cube")
    @experimental
    Body<native><epic_internal>:net_phys_box_part = net_phys_box_part{}
