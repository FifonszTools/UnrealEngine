---
name: pcg-mesh-partition
description: "Skill for reading and writing PCG-driven 3D terrain (MeshPartition) — a geometry-based replacement for heightmap landscapes. Use when working with PriorityLayers, WeightChannels, or PCG graphs that deform or sample terrain topology."
---

MeshPartition
MeshPartition is an UnrealEngine core technology for creating 3D terrain, it is replacing standard heightmap landscape with geometry. 
MeshPartitionModifiers are components that deform the geometry and each are assigned to a PriorityLayer. 


Priority Layers
PriorityLayers are used to control the writing order of MeshPartitionModifiers. The order is critical: modifiers assigned to a lower index PriorityLayer are built first. You can further use Sub-Priority to control the build order of multiple MeshPartitionModifiers within the same PriorityLayer. PriorityLayer is a string and Sub-Priority is a float.
PriorityLayers are defined in a MeshPartitionDefinition data asset, which is assigned to the MeshPartition in the level.

WeightChannels
WeightChannels are additional vertex attributes on the MeshPartition geometry along positions and normals. These are also defined on the MeshPartitionDefinition. It is often used to control material effects such as applying specific texture sets on the terrain (i.e.: Grass, Gravel, Dirt, etc).
The `Channels` parameter on `Write_MeshTerrain` must contain WeightChannel names that are defined in the `MeshPartitionDefinition` asset assigned to the MeshPartition actor in the level. Always query that asset first to know the valid channel names before authoring them in a graph.

MeshPartitionDefinition
MeshPartitionDefinition is a data asset assigned to the MeshPartition actor in the level. Always consult this data asset when working on a mesh terrain to know the available WeightChannels and PriorityLayers.

Reading the MeshPartitionDefinition — IMPORTANT
Do NOT guess property names on MeshPartitionDefinition. The class does not expose properties named 'WeightChannels' or 'PriorityLayers' directly. Always follow these two steps:
1-Discover actual property names. Call list_properties on the MeshPartitionDefinition asset path to get the real property names. 
2-Read the correct properties after inspecting the schema from list_properties, call get_properties with the confirmed names.

PCG nodes
PCG graphs can be a form of customizable MeshPartitionModifier.
The PCG MeshPartitionQuery and MeshPartitionWrite nodes can be configured to read the mesh up to a specific PriorityLayer and write results back to another specific PriorityLayer. The information read and written is the vertex positions and optionally WeightChannels. The portion of MeshPartition geometry captured by read and write are dependent on the PCG actor volume size and position.

MeshPartitionQuery has the following query mode:
Base: which is the base mesh before any modifiers.
Intermediate: which allows to target a specific PriorityLayer and Sub-Priority
Intermediate Layer: which allows to target a specific PriorityLayer only without specifying a Sub-Priority
Final: which is the final result including all priority layers.


By default, the MeshPartitionQuery node uses exclusive reading for intermediate modes. This means it reads the mesh data up to the specified PriorityLayer and Sub-Priority but does not include the data from that specified layer itself. You can change this behavior by enabling the inclusive option.

In a PCG graph, good practice is to use the same PriorityLayer name and Sub-Priority on both the MeshPartitionQuery and MeshPartitionWrite (knowing that the read mode is exclusive by default). This prevent feedback loops where each execution results gets fed back in. Another good practice is to have each effect sorted into their own PriorityLayer and Sub-Priority. 

PCG Primitives
The primitives available to work with are: GetMeshTerrain, ExtractMeshTerrainPoints and WriteMeshTerrain.

GetMeshTerrain basically just contains the MeshPartitionQuery node and returns a surface data type. If you want to then modify the terrain topology you need to convert from surface to points.

ExtractMeshTerrainPoints, convert meshterrain surface to points and store the points SourcePositions to be used by the WriteMeshTerrain primitive.

WriteMeshTerrain contains the MeshPartitionWrite node. However it is set up to also return the updated surface result in order to chain up addition operations if desired.
