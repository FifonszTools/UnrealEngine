---
name: pcg-instancing-on-mesh-actor
description: "Use when asked to scatter detail meshes (greebles) across static mesh actors with the Scatter_points_onto_Mesh_Actor PCG graph."
---

# Scatter detail meshes on static mesh actors

Use `GetGraphSchema` to inspect `/PCGPrimitives/Examples/Utilities/Scatter_points_onto_Mesh_Actor.Scatter_points_onto_Mesh_Actor`.
Set the target actors and detail meshes on a graph instance. For soft reference arrays, pass full object paths as strings.

## Size the details

Use the target's world-space dimensions directly. If starting from local mesh dimensions, apply the component's absolute world scale once.
For uniform scaling, enable `Uniform_Scale` and set the X component of `Scale_offset` to the desired detail width divided by its unscaled width.
For example, a 100 cm detail should use a scale of 10 to cover 10% of a 10,000 cm target's width.

## Control density

Poisson sampling can be expensive on large meshes. Start with one target, a low positive `Max_Points_Per_Mesh` and a generous `Sampling_Radius` in cm.
`Percent_Size_limit_for_sampling` sets a minimum radius relative to the target size. Lowering it can sharply increase density on large meshes.
Check spacing and point count before increasing density. If the count reaches the cap, raise it only if more instances are needed.
