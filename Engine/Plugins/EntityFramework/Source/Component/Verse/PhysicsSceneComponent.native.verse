# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }
using { /Verse.org/SceneGraph }
using { /Verse.org/Simulation }
using { /Verse.org/SpatialMath }

# Native implementation for entity.GetPhysicsSceneComponent() extension method
GetPhysicsSceneForEntity<native><epic_internal>(Entity:entity)<decides><predicts><reads>:physics_scene_component

EmptyOverlapHitsGenerator<epic_internal><native>()<predicts><reads>:generator(overlap_hit)

EmptySweepHitsGenerator<epic_internal><native>()<predicts><reads>:generator(sweep_hit)

@doc("Find all objects in the scene that currently overlap this entity.")
(Entity:entity).FindOverlapHits<public>()<reads>:generator(overlap_hit) =
    # (InEntity:entity).GetGlobalTransform is <transacts>, but a GetComponent + GlobalTransform workaround can achieve <reads>
    # Without a transform_component the result is empty, which matches FindEntityOverlaps: it needs one too.
    if(TransformComponent := Entity.GetComponent[transform_component]):
        return Entity.FindOverlapHits(TransformComponent.GlobalTransform)
    return EmptyOverlapHitsGenerator()

@doc("Find all objects in the scene that would overlap this entity if it were placed at GlobalTransform.")
(Entity:entity).FindOverlapHits<public>(GlobalTransform:transform)<reads>:generator(overlap_hit) =
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindEntityOverlaps(Entity, GlobalTransform)
    return EmptyOverlapHitsGenerator()

@doc("{
}Find all objects in the scene that would overlap Volume if they were placed at GlobalTransform. {
}NOTE: This entity defines the context(scene) for the query but does not otherwise take part in the sweep.")
(Entity:entity).FindOverlapHits<public>(GlobalTransform:transform, Volume:collision_volume)<reads>:generator(overlap_hit) =
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindShapeOverlaps(Volume, GlobalTransform)
    return EmptyOverlapHitsGenerator()

(Entity:entity).FindOverlapHitsPredicts<epic_internal>()<predicts><transacts>:generator(overlap_hit) =
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindEntityOverlapsPredicts(Entity, Entity.GetGlobalTransform())
    return EmptyOverlapHitsGenerator()

(Entity:entity).FindOverlapHitsPredicts<epic_internal>(GlobalTransform:transform, Volume:collision_volume)<predicts><reads>:generator(overlap_hit) =
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindShapeOverlapsPredicts(Volume, GlobalTransform)
    return EmptyOverlapHitsGenerator()

@doc("{
}Find objects in the scene that would intersect this entity if it were swept from its location along the Displacement vector. {
}Returns the first object interacting as collision_interaction.Block, and all objects interacting as collision_interaction.Overlap {
}encountered before the first block. Hits are sorted by hit distance, so the blocking hit will be last.")
(Entity:entity).FindSweepHits<public>(Displacement:vector3)<reads>:generator(sweep_hit) =
    # (InEntity:entity).GetGlobalTransform is <transacts>, but a GetComponent + GlobalTransform workaround can achieve <reads>
    # Without a transform_component the result is empty, which matches FindEntitySweepHits: it needs one too.
    if(TransformComponent := Entity.GetComponent[transform_component]):
        return Entity.FindSweepHits(Displacement, TransformComponent.GlobalTransform)
    return EmptySweepHitsGenerator()

@doc("{
}Find objects in the scene that would intersect this entity if it were swept from GlobalTransform along the Displacement vector. {
}Returns the first object interacting as collision_interaction.Block, and all objects interacting as collision_interaction.Overlap {
}encountered before the first block. Hits are sorted by hit distance, so the blocking hit will be last.")
(Entity:entity).FindSweepHits<public>(Displacement:vector3, StartGlobalTransform:transform)<reads>:generator(sweep_hit) =
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindEntitySweepHits(Entity, StartGlobalTransform, Displacement)
    return EmptySweepHitsGenerator()

@doc("{
}Find all objects in the scene that would intersect Volume if they were swept from GlobalTransform along the Displacement vector {
}Hits are sorted by hit distance. {
}NOTE: This entity defines the context(scene) for the query but does not otherwise take part in the sweep.")
(Entity:entity).FindSweepHits<public>(Displacement:vector3, StartGlobalTransform:transform, Volume:collision_volume)<reads>:generator(sweep_hit) = 
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindShapeSweepHits(Volume, StartGlobalTransform, Displacement)
    return EmptySweepHitsGenerator()

(Entity:entity).FindSweepHitsPredicts<epic_internal>(Displacement:vector3, StartGlobalTransform:transform, Volume:collision_volume)<predicts><reads>:generator(sweep_hit) =
    if (PhysicsScene := GetPhysicsSceneForEntity[Entity]):
        return PhysicsScene.FindShapeSweepHitsPredicts(Volume, StartGlobalTransform, Displacement)
    return EmptySweepHitsGenerator()


# The physics scene which owns all physics objects and provides scene query functionality.
physics_scene_component<native><epic_internal> := class<final><epic_internal><final_super>(component):

    # component interface
    OnInitializedInternal<native><override>():void
    OnUninitializingInternal<native><override>():void
    OnAddedToSceneInternal<native><override>():void
    OnRemovingFromSceneInternal<native><override>():void

    # Built here so scene queries never have to create them. See FHitPlaceholders.
    # Instantiated in Verse so they are CDO subobjects that survive cooking. Instances share the CDO's.
    DummyVolume<epic_internal><native>:collision_volume_internal := collision_volume_internal{}

    @available{MinUploadedAtFNVersion := 4300}
    MeshPartCache<epic_internal><native>:mesh_part_cache := mesh_part_cache{}

    # Find all overlaps for QueryShape at QueryTransform
    # Not all query shape types are supported - the query will fail if an unsupported type is used.
    # Supported shapes: sphere, capsule, box, convex hull
    FindShapeOverlaps<public><native>(
        QueryShape:collision_volume, 
        QueryTransform:transform
        )<reads>:generator(overlap_hit)

    FindShapeOverlapsPredicts<epic_internal><native>(
        QueryShape:collision_volume,
        QueryTransform:transform
        )<predicts><reads>:generator(overlap_hit)

    # Trace QueryShape from QueryTransform along the vector QueryTraceVector and return all hits
    # Not all query shape types are supported - the query will fail if an unsupported type is used.
    # Supported shapes: sphere, capsule, box, convex hull
    FindShapeSweepHits<public><native>(
        QueryShape:collision_volume, 
        QueryTransform:transform, 
        QueryTraceVector:vector3
        )<reads>:generator(sweep_hit)

    FindShapeSweepHitsPredicts<epic_internal><native>(
        QueryShape:collision_volume,
        QueryTransform:transform,
        QueryTraceVector:vector3
        )<predicts><reads>:generator(sweep_hit)

    # Find overlaps for QueryEntity at QueryTransform
    FindEntityOverlaps<public><native>(
        QueryEntity:entity, 
        QueryTransform:transform
        )<reads>:generator(overlap_hit)

    FindEntityOverlapsPredicts<epic_internal><native>(
        QueryEntity:entity,
        QueryTransform:transform
        )<predicts><reads>:generator(overlap_hit)

    # Trace QueryEntity from QueryTransform along the vector QueryTraceVector and return all hits
    FindEntitySweepHits<public><native>(
        QueryEntity:entity, 
        QueryTransform:transform, 
        QueryTraceVector:vector3
        )<reads>:generator(sweep_hit)


