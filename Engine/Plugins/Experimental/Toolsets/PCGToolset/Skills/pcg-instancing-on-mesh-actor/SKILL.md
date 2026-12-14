---
name: pcg-instancing-on-mesh-actor
description: "Instancing on Mesh Actors also called greeble effect. This skill is a more advanced workflow, and a guide to use the Scatter_points_onto_Mesh_Actor PCG graph template and should be used only when specifically called by the user. For regular PCG operations refer to other available PCG skills."
---

Use the PCG graph scatter point onto mesh actor to scatter sci-fi greeble assets onto static mesh actors. You can find it here:
/PCGPrimitives/Examples/Utilities/Scatter_points_onto_Mesh_Actor.Scatter_points_onto_Mesh_Actor

This graph uses Poisson sampling, which can create an extreme number of points on large or highly scaled meshes if the radius is too small. Always optimize for safety first.

Rules

Assess the size of the target mesh actor by looking at its original static mesh size multiplied by its current world scale.

Start with a large Sampling Radius.

Use Max Points Per Mesh to cap point generation.

Use Percent Size Limit for Sampling to prevent unsafe sampling on very large meshes.

Remember: lower values of Percent_Size_limit_for_sampling allow MORE points. Be cautious — this is the PRIMARY density driver on large meshes, and it overrides Sampling_Radius.

Asset Path Formatting

The content browser returns raw paths (e.g. /Path/To/Asset) which are NOT valid Soft Object Paths.
You MUST call load_asset on every raw path first — the returned refPath contains the correctly formatted Soft Object Path (with the .AssetName suffix).
Always do this for every asset before passing paths.

When calling SetGraphInstanceParams, pass asset and actor references as plain STRINGS using the .AssetName suffix format:
  e.g. "/Path/To/Asset.AssetName"
Do NOT pass them as objects with a refPath key — this format does NOT work for array parameters and will resolve to None.

Scale Assessment (MANDATORY before setting Scale_offset)

Never assume a default Scale_offset. Always derive it from a proper size comparison:

1. Get the bounds of the target mesh actor using get_bounds, then multiply each axis by the actor's world scale to get its effective world size.

2. Get the bounds of each greeble asset to scatter using get_bounds to determine their effective size.

3. Compare the two:
   - Compute the approximate ratio between the target mesh's smallest significant axis and the greeble asset's largest axis.
   - This ratio gives you the baseline Scale_offset needed for the greeble pieces to be visible and proportionate on the target mesh.
   - Example: if the target mesh is 10000 units wide and the greeble asset is 100 units wide, a ratio of ~10 means a Scale_offset of 10 would make the greeble piece occupy roughly 1/10th of the mesh — a reasonable starting point.

4. Use this computed ratio as your initial Scale_offset. Adjust up or down based on visual feedback.

Procedure

1. Take a screenshot of the scene before applying greebling.

2. Identify the target static mesh actor(s).
   - Call get_actor_transform to get world scale.
   - Call get_bounds on the static mesh to get local size.
   - Multiply bounds extents by world scale to get effective world size.

3. Gather the assets to scatter.
   - Call load_asset on all of them to get valid soft object paths.
   - Call get_bounds on each greeble asset to get their size.

4. Compare target mesh world size vs greeble asset size to derive an appropriate Scale_offset (see Scale Assessment above).

5. Spawn the PCG graph instance for each target actor with these conservative starting values:
   - Sampling_Radius: 500
   - Max_Points_Per_Mesh: 50
   - Percent_Size_limit_for_sampling: 0.5
   - Scale_offset: derived from size comparison above
   - Uniform_Scale: true
   - Random_Range_Rotation Z: 180

6. Execute and take a screenshot. If greeble pieces are not visible or too small, revisit the size comparison and adjust Scale_offset.

7. Once pieces are visible at correct scale, tune density using this order:
   a. Lower Percent_Size_limit_for_sampling first (0.5 → 0.1 → 0.05 → 0.02)
   b. Then raise Max_Points_Per_Mesh (50 → 150 → 300 → 600)
   c. Then lower Sampling_Radius (500 → 300 → 200 → 100)

8. Take a screenshot after each change and compare. Iterate up to 4 times maximum.

Adjustment logic

Pieces not visible or too small -> re-check size comparison and increase Scale_offset accordingly.

Too few visible pieces / too sparse -> lower Percent_Size_limit_for_sampling first, then raise Max_Points_Per_Mesh.

Too many points or pieces heavily overlapping -> raise Percent_Size_limit_for_sampling and/or reduce Max_Points_Per_Mesh.

On very large meshes, stay conservative with density even if the first result looks sparse — confirm scale is correct first.

Objective

Create visible greebling detail while avoiding excessive point counts, editor freezes, or crashes.
Jot something down
