# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Assets }
using { /Verse.org/Native }
using { /Verse.org/SceneGraph }
using { /Verse.org/Simulation }
using { /Verse.org/SpatialMath }
using { /Verse.org/Temporary/EpicGamesRestricted/Network }

TestPhysicsHook<epic_internal> := module:
    
    # ----------------------------------------------------------------------
    # Test Setup and Helpers
    # ----------------------------------------------------------------------

    UE_KINDA_SMALL_NUMBER:float = 1e-4

    # Starts a CVD recording, or joins one an overlapping testcase already started, and adds TestcaseName to the
    # recording's TestcaseMapping.txt. Returns false when something else is already recording, since taking that
    # over would lose its capture.
    # Timeout = seconds of recording this testcase needs. Going past it stops the recording, so a testcase that
    # never calls EndCVD cannot keep it open for a whole automation run. Nothing counts that time on the
    # physics_test_visualizer_component path, where the recording lasts until someone stops it.
    BeginCVD<epic_internal><native>(TestcaseName:string, Timeout:float):logic
    # Releases TestcaseName's hold on the recording, stopping it once every testcase that called BeginCVD has
    # called EndCVD. bPassed decides whether the .utrace is kept: one whose testcases all passed is deleted,
    # because the folder it sits in is uploaded and only the failures are worth reading.
    EndCVD<epic_internal><native>(TestcaseName:string, bPassed:logic):void

    # FORT-944769: calls FVersePhysicsScene::EntityOverlapRigidBody for the physics body of the mesh_component of
    # QueryEntity, and returns how many of the overlaps are with TargetEntity. Returns -1 if QueryEntity has no physics
    # body. OwnerCurrentTransform is passed as the current transform of the owner, so a test can make the physics body
    # look offset from its owner.
    CountEntityOverlapRigidBodyHits<epic_internal><native>(
        QueryEntity:entity, OwnerQueryTransform:transform, OwnerCurrentTransform:transform, TargetEntity:entity
        )<transacts>:int

    # Recorded seconds RunTest reserves per testcase. Nothing here is measured yet, so this is one flat
    # assumption picked to clear the slowest testcase by a wide margin (Test_LUF asks for 40s).
    CVDTestcaseTimeoutSeconds:float = 120.0

    # UE-386238 geometry. Spheres drop from here, clear of the overlap volume, and are spaced
    # along Left with a centimetre of clearance so neighbours are not spawned in contact.
    DynamicSphereDropUp:float = 300.0
    DynamicSphereRowPitch:float = 101.0
    DynamicSphereSettleSeconds:float = 1.5

    # UE-386246: long enough for the dropped sphere to land and raise collision events before removal.
    CollisionRemovalDelaySeconds:float = 1.0

    # UE-397945: inputs that the has_dynamics functions must reject.
    NonFiniteTestVectors:[]vector3 = array:
        vector3{Left:=NaN,Up:=NaN,Forward:=NaN}
        vector3{Left:=Inf,Up:=Inf,Forward:=Inf}
        vector3{Left:=-Inf,Up:=-Inf,Forward:=-Inf}
        # One invalid component must be enough to reject the whole vector
        vector3{Left:=NaN,Up:=2.0,Forward:=3.0}
        vector3{Left:=1.0,Up:=Inf,Forward:=3.0}
        vector3{Left:=1.0,Up:=2.0,Forward:=-Inf}

    # UE-397945: how long a check that expects NO change in velocity waits before reading it. A check that expects a
    # change waits with AwaitSpeed instead, because a GC stall on the new VM can delay the next physics step past any
    # fixed wait.
    NonFiniteApplyWaitSeconds:float = 0.2

    # How long AwaitSpeed and AwaitUp wait for a physics result before the test's own check runs anyway. They poll
    # every 0.2 s and return as soon as the result shows, so a passing test does not wait this long.
    PhysicsResultTimeoutSeconds:float = 2.0

    # UE-384013: how far Test_LUF waits for its physics sphere to turn or move before comparing directions. Small, so
    # the turn stays far from the angles where its axis stops being well defined.
    LUFMinTurnRadians:float = 0.05
    LUFMinMoveCentimeters:float = 1.0

    # UE-397166: tolerance for velocities that come from two different ways of applying the same impulse or force.
    # The two ways do the calculation in a different order, so rounding error can make the results different.
    AtPositionVelocityTolerance:float = 0.001

    # UE-400981: tolerance for a speed that the physics simulation has reduced to a limit.
    MaxVelocityTolerance:float = 0.01

    # UE-393168: the SetDynamic tests require the sphere to fall at least this far, in centimeters, so that a sphere
    # that does not move fails. A free fall covers it in about 0.32 s under default gravity.
    SetDynamicMinFallDistance:float = 50.0

    # UE-393168: relative tolerance when comparing the masses of two identical spheres
    MassRelativeTolerance:float = 0.001

    # Test_ApplyLinearImpulse requires the sphere to rise at least this far, in centimeters. A sphere that does not
    # move stays exactly at its start, so a check that it only did not fall would pass it.
    ApplyLinearImpulseMinRise:float = 10.0

    # Test_GravityGroupIndex requires the sphere to move at least this far sideways, in centimeters. The C++ spec
    # sets gravity group 1 to 10 cm/s^2, so the sphere moves about 0.8 cm in the 0.4 seconds the test waits.
    GravityGroupMinSideDistance:float = 0.1

    @available{MinUploadedAtFNVersion := 4100}
    physics_test<epic_internal><native> := enum<open>:
        Test_SetDynamic
        Test_ApplyLinearImpulse
        Test_LUF
        Test_CollisionEvents
        Test_OverlapEnteredEventFires
        Test_OverlapExitedEventFires
        Test_OverlapPerMeshPartScoping
        Test_OverlapHitPayload
        Test_FindOverlapHits_MeshParts
        Test_FindSweepHits_MeshParts
        Test_Gravity
        Test_MaxAngularVelocity
        Test_SleepType
        Test_Collision_Material
        Test_UE_Collision_Material
        Test_UE_Collision_Material_PublicAPI_Interaction
        Test_AssociationNOOP
        Test_CollisionEventNOOP
        Test_CollisionEventMeshPartFiltering
        Test_SourceMeshPart_UnsetForComponentQuery
        Test_SourceMeshPart_SetForMeshPartOverlapEvent
        Test_SourceMeshPart_SetForMeshPartCollisionEvent
        Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent
        Test_TargetMeshPart_UnsetForOverlapQuery
        Test_TargetMeshParts_MultipleHits
        Test_TargetMeshPart_CollisionExitIsPerPart
        Test_CanAffectNavigation
        Test_CanAffectNavigationIsIndependentOfCollidable
        Test_SetDynamicDoesntDropTransform_Instantiation
        Test_SetDynamicDoesntDropTransform_Teleportation
        Test_CollisionEventsFreeFall
        Test_SameFrameMoveVisibleToOverlapQuery
        Test_SameFrameMoveVisibleToSweepQuery
        Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover
        Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover
        Test_MoverSeesOwnSameFrameAddedExit
        Test_StationaryListenerSeesPlacedMoverExit
        Test_LateListenerSeesPlacedMoverExit
        Test_FindOverlapHits_DynamicMeshPart_Single
        Test_FindOverlapHits_DynamicMeshParts_Multiple
        Test_FindOverlapHits_DynamicMeshPart_AfterRemoval
        Test_CollisionEventsStopAfterRemoveFromParent
        Test_CollisionEvents_ActorTarget
        Test_FindSweepHits_DynamicMeshParts
        Test_SetLinearVelocity_NonFinite
        Test_SetAngularVelocity_NonFinite
        Test_ApplyLinearImpulse_NonFinite
        Test_ApplyAngularImpulse_NonFinite
        Test_ApplyForce_NonFinite
        Test_ApplyTorque_NonFinite
        Test_Getters_NoBody
        Test_Getters_SingleBody
        Test_KinematicBodyIgnoresMotionChanges
        Test_ApplyLinearImpulseAtPosition
        Test_ApplyForceAtPosition
        Test_GetVelocityAtPosition
        Test_ApplyLinearImpulseAtPosition_NonFinite
        Test_ApplyForceAtPosition_NonFinite
        Test_MaxLinearVelocity
        Test_MaxAngularVelocityLimit
        Test_MaxVelocity_Rejected
        Test_GetCenterOfMassPosition
        Test_SetDynamic_CollidableAndQueryable
        Test_SetDynamic_CollidableOnly
        Test_SetDynamic_QueryableOnly
        Test_SetDynamic_NoCollision
        Test_SetDynamic_QueryableOnly_FlagsAfter
        Test_SetDynamic_NoCollision_FlagsAfter
        Test_Mass_CollidableOnly
        Test_Mass_QueryableOnly
        Test_Mass_NoCollision
        Test_NoPhysicsBody_UntilDynamic
        Test_NoPhysicsBody_UntilCollidable
        Test_SameFrameAddVisibleToOverlapQuery
        Test_SameFrameAddVisibleToSweepQuery
        Test_SameFrameRemoveVisibleToOverlapQuery
        Test_SameFrameRemoveVisibleToSweepQuery
        Test_SameFrameAddedChildVisibleToOverlapQuery
        # Test_GravityGroupIndex is left out on purpose: it needs C++ to set gravity group 1's gravity first,
        # so physics_test_visualizer_component cannot run it. The C++ spec calls the method directly.
        Test_Handles_EntityHandle
        Test_Handles_ComponentHandle
        Test_Handles_MeshPartHandle
        Test_Handles_MakeMeshPartHandle
        Test_Handles_DummyMeshPartHandle
        Test_Handles_FromSweepQuery
        Test_FindOverlapHits_UsesQueryScale
        Test_FindOverlapHits_QueryScaleReplacesEntityScale
        Test_FindSweepHits_UsesQueryScale
        Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner
        Test_FindOverlapHits_VolumeUsesQueryScale
        Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft
        Test_FindOverlapHits_CapsuleVolumeUsesQueryScale
        Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight
        Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps
        Test_FindSweepHits_VolumeUsesQueryScale
        Test_FindOverlapHits_NonUniformEntityScale
        Test_EntityScaleChange_ScalesSphereBody
        Test_EntityScaleChange_ScalesCubeBody

    # These names key the CVD recording, so they have to stay stable and match the spelling the automation spec uses.
    @available{MinUploadedAtFNVersion := 4100}
    ToString(In:physics_test)<transacts>:string =
        Mapping:[physics_test]string := map:
            physics_test.Test_SetDynamic => "Test_SetDynamic"
            physics_test.Test_ApplyLinearImpulse => "Test_ApplyLinearImpulse"
            physics_test.Test_LUF => "Test_LUF"
            physics_test.Test_CollisionEvents => "Test_CollisionEvents"
            physics_test.Test_OverlapEnteredEventFires => "Test_OverlapEnteredEventFires"
            physics_test.Test_OverlapExitedEventFires => "Test_OverlapExitedEventFires"
            physics_test.Test_OverlapPerMeshPartScoping => "Test_OverlapPerMeshPartScoping"
            physics_test.Test_OverlapHitPayload => "Test_OverlapHitPayload"
            physics_test.Test_FindOverlapHits_MeshParts => "Test_FindOverlapHits_MeshParts"
            physics_test.Test_FindSweepHits_MeshParts => "Test_FindSweepHits_MeshParts"
            physics_test.Test_Gravity => "Test_Gravity"
            physics_test.Test_MaxAngularVelocity => "Test_MaxAngularVelocity"
            physics_test.Test_SleepType => "Test_SleepType"
            physics_test.Test_Collision_Material => "Test_Collision_Material"
            physics_test.Test_UE_Collision_Material => "Test_UE_Collision_Material"
            physics_test.Test_UE_Collision_Material_PublicAPI_Interaction => "Test_UE_Collision_Material_PublicAPI_Interaction"
            physics_test.Test_AssociationNOOP => "Test_AssociationNOOP"
            physics_test.Test_CollisionEventNOOP => "Test_CollisionEventNOOP"
            physics_test.Test_CollisionEventMeshPartFiltering => "Test_CollisionEventMeshPartFiltering"
            physics_test.Test_SourceMeshPart_UnsetForComponentQuery => "Test_SourceMeshPart_UnsetForComponentQuery"
            physics_test.Test_SourceMeshPart_SetForMeshPartOverlapEvent => "Test_SourceMeshPart_SetForMeshPartOverlapEvent"
            physics_test.Test_SourceMeshPart_SetForMeshPartCollisionEvent => "Test_SourceMeshPart_SetForMeshPartCollisionEvent"
            physics_test.Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent => "Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent"
            physics_test.Test_TargetMeshPart_UnsetForOverlapQuery => "Test_TargetMeshPart_UnsetForOverlapQuery"
            physics_test.Test_TargetMeshParts_MultipleHits => "Test_TargetMeshParts_MultipleHits"
            physics_test.Test_TargetMeshPart_CollisionExitIsPerPart => "Test_TargetMeshPart_CollisionExitIsPerPart"
            physics_test.Test_CanAffectNavigation => "Test_CanAffectNavigation"
            physics_test.Test_CanAffectNavigationIsIndependentOfCollidable => "Test_CanAffectNavigationIsIndependentOfCollidable"
            physics_test.Test_SetDynamicDoesntDropTransform_Instantiation => "Test_SetDynamicDoesntDropTransform_Instantiation"
            physics_test.Test_SetDynamicDoesntDropTransform_Teleportation => "Test_SetDynamicDoesntDropTransform_Teleportation"
            physics_test.Test_CollisionEventsFreeFall => "Test_CollisionEventsFreeFall"
            physics_test.Test_SameFrameMoveVisibleToOverlapQuery => "Test_SameFrameMoveVisibleToOverlapQuery"
            physics_test.Test_SameFrameMoveVisibleToSweepQuery => "Test_SameFrameMoveVisibleToSweepQuery"
            physics_test.Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover => "Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover"
            physics_test.Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover => "Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover"
            physics_test.Test_MoverSeesOwnSameFrameAddedExit => "Test_MoverSeesOwnSameFrameAddedExit"
            physics_test.Test_StationaryListenerSeesPlacedMoverExit => "Test_StationaryListenerSeesPlacedMoverExit"
            physics_test.Test_LateListenerSeesPlacedMoverExit => "Test_LateListenerSeesPlacedMoverExit"
            physics_test.Test_FindOverlapHits_DynamicMeshPart_Single => "Test_FindOverlapHits_DynamicMeshPart_Single"
            physics_test.Test_FindOverlapHits_DynamicMeshParts_Multiple => "Test_FindOverlapHits_DynamicMeshParts_Multiple"
            physics_test.Test_FindOverlapHits_DynamicMeshPart_AfterRemoval => "Test_FindOverlapHits_DynamicMeshPart_AfterRemoval"
            physics_test.Test_CollisionEventsStopAfterRemoveFromParent => "Test_CollisionEventsStopAfterRemoveFromParent"
            physics_test.Test_CollisionEvents_ActorTarget => "Test_CollisionEvents_ActorTarget"
            physics_test.Test_FindSweepHits_DynamicMeshParts => "Test_FindSweepHits_DynamicMeshParts"
            physics_test.Test_SetLinearVelocity_NonFinite => "Test_SetLinearVelocity_NonFinite"
            physics_test.Test_SetAngularVelocity_NonFinite => "Test_SetAngularVelocity_NonFinite"
            physics_test.Test_ApplyLinearImpulse_NonFinite => "Test_ApplyLinearImpulse_NonFinite"
            physics_test.Test_ApplyAngularImpulse_NonFinite => "Test_ApplyAngularImpulse_NonFinite"
            physics_test.Test_ApplyForce_NonFinite => "Test_ApplyForce_NonFinite"
            physics_test.Test_ApplyTorque_NonFinite => "Test_ApplyTorque_NonFinite"
            physics_test.Test_Getters_NoBody => "Test_Getters_NoBody"
            physics_test.Test_Getters_SingleBody => "Test_Getters_SingleBody"
            physics_test.Test_KinematicBodyIgnoresMotionChanges => "Test_KinematicBodyIgnoresMotionChanges"
            physics_test.Test_ApplyLinearImpulseAtPosition => "Test_ApplyLinearImpulseAtPosition"
            physics_test.Test_ApplyForceAtPosition => "Test_ApplyForceAtPosition"
            physics_test.Test_GetVelocityAtPosition => "Test_GetVelocityAtPosition"
            physics_test.Test_ApplyLinearImpulseAtPosition_NonFinite => "Test_ApplyLinearImpulseAtPosition_NonFinite"
            physics_test.Test_ApplyForceAtPosition_NonFinite => "Test_ApplyForceAtPosition_NonFinite"
            physics_test.Test_MaxLinearVelocity => "Test_MaxLinearVelocity"
            physics_test.Test_MaxAngularVelocityLimit => "Test_MaxAngularVelocityLimit"
            physics_test.Test_MaxVelocity_Rejected => "Test_MaxVelocity_Rejected"
            physics_test.Test_GetCenterOfMassPosition => "Test_GetCenterOfMassPosition"
            physics_test.Test_SetDynamic_CollidableAndQueryable => "Test_SetDynamic_CollidableAndQueryable"
            physics_test.Test_SetDynamic_CollidableOnly => "Test_SetDynamic_CollidableOnly"
            physics_test.Test_SetDynamic_QueryableOnly => "Test_SetDynamic_QueryableOnly"
            physics_test.Test_SetDynamic_NoCollision => "Test_SetDynamic_NoCollision"
            physics_test.Test_SetDynamic_QueryableOnly_FlagsAfter => "Test_SetDynamic_QueryableOnly_FlagsAfter"
            physics_test.Test_SetDynamic_NoCollision_FlagsAfter => "Test_SetDynamic_NoCollision_FlagsAfter"
            physics_test.Test_Mass_CollidableOnly => "Test_Mass_CollidableOnly"
            physics_test.Test_Mass_QueryableOnly => "Test_Mass_QueryableOnly"
            physics_test.Test_Mass_NoCollision => "Test_Mass_NoCollision"
            physics_test.Test_NoPhysicsBody_UntilDynamic => "Test_NoPhysicsBody_UntilDynamic"
            physics_test.Test_NoPhysicsBody_UntilCollidable => "Test_NoPhysicsBody_UntilCollidable"
            physics_test.Test_SameFrameAddVisibleToOverlapQuery => "Test_SameFrameAddVisibleToOverlapQuery"
            physics_test.Test_SameFrameAddVisibleToSweepQuery => "Test_SameFrameAddVisibleToSweepQuery"
            physics_test.Test_SameFrameRemoveVisibleToOverlapQuery => "Test_SameFrameRemoveVisibleToOverlapQuery"
            physics_test.Test_SameFrameRemoveVisibleToSweepQuery => "Test_SameFrameRemoveVisibleToSweepQuery"
            physics_test.Test_SameFrameAddedChildVisibleToOverlapQuery => "Test_SameFrameAddedChildVisibleToOverlapQuery"
            physics_test.Test_Handles_EntityHandle => "Test_Handles_EntityHandle"
            physics_test.Test_Handles_ComponentHandle => "Test_Handles_ComponentHandle"
            physics_test.Test_Handles_MeshPartHandle => "Test_Handles_MeshPartHandle"
            physics_test.Test_Handles_MakeMeshPartHandle => "Test_Handles_MakeMeshPartHandle"
            physics_test.Test_Handles_DummyMeshPartHandle => "Test_Handles_DummyMeshPartHandle"
            physics_test.Test_Handles_FromSweepQuery => "Test_Handles_FromSweepQuery"
            physics_test.Test_FindOverlapHits_UsesQueryScale => "Test_FindOverlapHits_UsesQueryScale"
            physics_test.Test_FindOverlapHits_QueryScaleReplacesEntityScale => "Test_FindOverlapHits_QueryScaleReplacesEntityScale"
            physics_test.Test_FindSweepHits_UsesQueryScale => "Test_FindSweepHits_UsesQueryScale"
            physics_test.Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner => "Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner"
            physics_test.Test_FindOverlapHits_VolumeUsesQueryScale => "Test_FindOverlapHits_VolumeUsesQueryScale"
            physics_test.Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft => "Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft"
            physics_test.Test_FindOverlapHits_CapsuleVolumeUsesQueryScale => "Test_FindOverlapHits_CapsuleVolumeUsesQueryScale"
            physics_test.Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight => "Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight"
            physics_test.Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps => "Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps"
            physics_test.Test_FindSweepHits_VolumeUsesQueryScale => "Test_FindSweepHits_VolumeUsesQueryScale"
            physics_test.Test_FindOverlapHits_NonUniformEntityScale => "Test_FindOverlapHits_NonUniformEntityScale"
            physics_test.Test_EntityScaleChange_ScalesSphereBody => "Test_EntityScaleChange_ScalesSphereBody"
            physics_test.Test_EntityScaleChange_ScalesCubeBody => "Test_EntityScaleChange_ScalesCubeBody"
        if:
            String := Mapping[In]
        then:
            return String
        return "Unknown physics_test"

    # Intentionally no @hide_in_editor
    # For running tests locally in real time in UEFN
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    physics_test_visualizer_component<epic_internal> := class<final_super><epic_internal>(component):

        @editable
        var TestToRun<epic_internal>:physics_test = physics_test.Test_SetDynamic

        @editable
        var AutoRun<public>:logic = true

        @editable
        var PIE_Cleanup<public>:logic = false

        @editable
        var OffsetLocation<public>:vector3 = vector3{Forward := 0.0, Left := 0.0, Up := 0.0}

        Run<epic_internal>()<suspends>:test_physics_result = 
            TestPhysicsComponent:test_physics_component = test_physics_component{Entity := Entity}
            Entity.AddComponents(array{TestPhysicsComponent})
            return TestPhysicsComponent.RunTest(TestToRun, PIE_Cleanup, ?Offset := OffsetLocation)

        OnSimulate<override>()<suspends>:void = 
            if(AutoRun?) then Run()

    test_physics_result<epic_internal><native> := class<final><epic_internal>():
        var Success<epic_internal><native>:logic
        var What<epic_internal><native>:string = ""

    Fail<constructor>(Error:string) := test_physics_result:
        Success := false
        What := Error

    Succeed<constructor>(?AdditionalInfo:string = "") := test_physics_result:
        Success := true
        What := AdditionalInfo

    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    test_physics_cube_part<native><epic_internal> := class<epic_internal>(mesh_part, has_collision): # Temp: Until virtual_class
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    test_physics_cube_mesh_component<native><epic_internal> := class<final_super><epic_internal>(mesh_component):
        Mesh<override>:mesh = MakeAsset(mesh, "/VerseEngineAssets/Cube.Cube")
        @experimental
        Body<native><epic_internal>:test_physics_cube_part = test_physics_cube_part{ Owner := InitializerSelf(mesh_component) }
 
    # UE-386237: a cube whose mesh_part carries has_dynamics. test_physics_cube_part is collision-only and
    # test_physics_sphere_part rolls once it lands, so neither can hold a fixed spot on the sweep line.
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    test_physics_dynamic_cube_part<epic_internal> := class<epic_internal>(mesh_part, has_dynamics, has_collision):

    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    test_physics_dynamic_cube_mesh_component<epic_internal> := class<final_super><epic_internal>(mesh_component):
        Mesh<override>:mesh = MakeAsset(mesh, "/VerseEngineAssets/Cube.Cube")
        @experimental
        Body<epic_internal>:test_physics_dynamic_cube_part = test_physics_dynamic_cube_part{ Owner := InitializerSelf(mesh_component) }

    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    test_physics_sphere_part<native><epic_internal> := class<epic_internal>(mesh_part, has_dynamics, has_collision, has_ue_physics_properties): # Temp: Until virtual_class
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    test_physics_sphere_mesh_component<native><epic_internal> := class<final_super><epic_internal>(mesh_component):
        Mesh<override>:mesh = MakeAsset(mesh, "/VerseEngineAssets/Sphere.Sphere")
        @experimental
        Body<native><epic_internal>:test_physics_sphere_part = test_physics_sphere_part{ Owner := InitializerSelf(mesh_component) }
 
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    left_cube_mesh_part<epic_internal> := class<epic_internal>(mesh_part, has_collision): # Temp: Until virtual_class
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    right_cube_mesh_part<epic_internal> := class<epic_internal>(mesh_part, has_collision): # Temp: Until virtual_class
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    left_right_cube_mesh_component<epic_internal> := class<final_super><epic_internal>(mesh_component):
        Mesh<override>:mesh = MakeAsset(mesh, "/EntityFrameworkTests/PhysicsTest/LeftRightCube.LeftRightCube")
        @experimental
        Left<epic_internal>:left_cube_mesh_part = left_cube_mesh_part{ Owner := InitializerSelf(mesh_component) }
        @experimental
        Right<epic_internal>:right_cube_mesh_part = right_cube_mesh_part{ Owner := InitializerSelf(mesh_component) }

    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    association_noop_cube_bodies_mesh_part<epic_internal> := class<epic_internal>(mesh_part, has_dynamics, has_collision): # Temp: Until virtual_class
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    association_noop_cube_shapes_mesh_part<epic_internal> := class<epic_internal>(mesh_part, has_dynamics, has_collision): # Temp: Until virtual_class
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    association_noop_cube_mesh_component<epic_internal> := class<final_super><epic_internal>(mesh_component):
        Mesh<override>:mesh = MakeAsset(mesh, "/EntityFrameworkTests/PhysicsTest/AssociationNOOPCube.AssociationNOOPCube")
        @experimental
        Bodies<epic_internal>:association_noop_cube_bodies_mesh_part = association_noop_cube_bodies_mesh_part{ Owner := InitializerSelf(mesh_component) }
        @experimental
        Shapes<epic_internal>:association_noop_cube_shapes_mesh_part = association_noop_cube_shapes_mesh_part{ Owner := InitializerSelf(mesh_component) }

    # UE-386246: counts one has_collision event, and how many arrived after the owner's simulation ended.
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    collision_event_tally<epic_internal> := class<final><epic_internal>():
        var Count<epic_internal>:int = 0
        var CountAtEndSimulation<epic_internal>:int = 0

        @experimental
        OnHits<epic_internal>(Hits:generator(collision_hit)):void =
            set Count += 1

        MarkEndSimulation<epic_internal>():void =
            set CountAtEndSimulation = Count

        CountAfterEndSimulation<epic_internal>()<transacts>:int = Count - CountAtEndSimulation

        Summary<epic_internal>(Name:string):string = "{Name} {CountAtEndSimulation}->{Count}"

    # UE-386246: subscribes to Begin / Collided / End and never cancels, so a delivery after removal shows up.
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    collision_event_counter_component<epic_internal> := class<final_super><epic_internal>(component):
        BeginCollision<epic_internal>:collision_event_tally = collision_event_tally{}
        Collided<epic_internal>:collision_event_tally = collision_event_tally{}
        EndCollision<epic_internal>:collision_event_tally = collision_event_tally{}
        var Subscriptions<epic_internal>:[]cancelable = array{}
        var EndSimulationCount<epic_internal>:int = 0

        OnBeginSimulation<override>():void =
            (super:)OnBeginSimulation()
            if (Mesh := Entity.GetComponent[test_physics_cube_mesh_component]):
                set Subscriptions = array:
                    Mesh.Body.GetBeginCollisionEvent().Subscribe(BeginCollision.OnHits)
                    Mesh.Body.GetCollisionEvent().Subscribe(Collided.OnHits)
                    Mesh.Body.GetEndCollisionEvent().Subscribe(EndCollision.OnHits)

        OnEndSimulation<override>():void =
            (super:)OnEndSimulation()
            for (Tally : Tallies()):
                Tally.MarkEndSimulation()
            set EndSimulationCount += 1

        Tallies<epic_internal>()<transacts>:[]collision_event_tally = array{BeginCollision, Collided, EndCollision}

        EventsAfterEndSimulation<epic_internal>()<transacts>:int =
            var Total:int = 0
            for (Tally : Tallies()):
                set Total += Tally.CountAfterEndSimulation()
            Total

        Summary<epic_internal>():string =
            "{BeginCollision.Summary("Begin")}, {Collided.Summary("Collided")}, {EndCollision.Summary("End")}"

    # UE-386246: calls Entity.RemoveFromParent() on its own entity DelaySeconds into simulation.
    @hide_in_editor
    @available{MinUploadedAtFNVersion := 4300}
    remove_from_parent_after_delay_component<epic_internal> := class<final_super><epic_internal>(component):
        DelaySeconds<epic_internal>:float

        OnSimulate<override>()<suspends>:void =
            Sleep(DelaySeconds)
            Entity.RemoveFromParent()

    # UE-386246: makes its entity's sphere mesh_part dynamic on BeginSimulation.
    @hide_in_editor
    @experimental
    @available{MinUploadedAtFNVersion := 4100}
    set_dynamic_on_begin_simulation_component<epic_internal> := class<final_super><epic_internal>(component):
        OnBeginSimulation<override>():void =
            (super:)OnBeginSimulation()
            if (Mesh := Entity.GetComponent[test_physics_sphere_mesh_component]):
                Mesh.Body.SetDynamic(true)

    hit_history_type := enum<open>:
        CollisionEntered
        Collision
        CollisionExited

    ToString(In:hit_history_type)<transacts>:string = 
        Mapping:[hit_history_type]string := map:
            hit_history_type.CollisionEntered => "CollisionEntered"
            hit_history_type.Collision => "Collision"
            hit_history_type.CollisionExited => "CollisionExited"
        if:
            String := Mapping[In]
        then:
            return String
        return "Unknown hit_history_type"

    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    hit_history_entry := class<final><epic_internal>():
        Type:hit_history_type
        Hit:collision_hit

    overlap_history_type := enum<open>:
        OverlapEntered
        OverlapExited

    ToString(In:overlap_history_type)<transacts>:string =
        Mapping:[overlap_history_type]string := map:
            overlap_history_type.OverlapEntered => "OverlapEntered"
            overlap_history_type.OverlapExited => "OverlapExited"
        if:
            String := Mapping[In]
        then:
            return String
        return "Unknown overlap_history_type"

    @experimental
    overlap_history_entry := class<final><epic_internal>():
        Type:overlap_history_type
        Hit:overlap_hit

    ################################################################################################################
    # Begin Conditional <suspends>
    # Conditional <suspends> to get more consistent awaits. 
    # CI struggles to get consistent timing between physics and Verse using just Sleep()
    # TODO: Implement this in all tests that use Sleep()
    ################################################################################################################
    
    cond<internal> := class<internal><abstract>(): 
        Await<internal>()<suspends>:logic # true = success, false = failed. TODO: Is there a better pattern for this? This is for cond_timeout (false = timed out)
        Condition<internal>():logic # Intentionally not failable; Otherwise, we force <transacts> with <decides><transacts>. Using logic instead

    cond_timeout<internal> := class<abstract><internal>(cond):
        Await<override>()<suspends>:logic = 
            var TimePassed:float = 0.0
            loop:
                ConditionRet:logic := Condition()
                if(ConditionRet?):
                    return true
                if(TimePassed >= Timeout):
                    return false # Timeout
                Sleep(Timestep)
                set TimePassed += Timestep
        Timeout<internal>:float
        Timestep<internal>:float = 0.2

    @experimental
    cond_rest_timeout<internal> := class<internal>(cond_timeout):
        Await<override>()<suspends>:logic = 
            var SuccessCount:int = 0
            var TimePassed:float = 0.0
            loop:
                ConditionRet:logic := Condition()
                if(ConditionRet?):
                    set SuccessCount += 1
                    if(SuccessCount >= SuccessCountGoal):
                        return true # Body has been at rest for long enough
                else:
                    set SuccessCount = 0
                if(TimePassed >= Timeout):
                    return false # Timeout
                Sleep(Timestep)
                set TimePassed += Timestep
        SuccessCountGoal:int = 5 # How many Timestep frames does the body have to be at rest before we consider it to be at rest?
        Epsilon:float = 0.01 
        # Depends on `/Verse.org/SceneGraph/has_dynamics`, which is gated at `41.00`.
        @available{MinUploadedAtFNVersion := 4100}
        Dyn<internal>:has_dynamics
        Timestep<override>:float = 0.2
        Timeout<override>:float
        Condition<override>():logic = 
            LinVel:vector3 := Dyn.GetLinearVelocity()
            if(LinVel.Length() < Epsilon) then return true else false

    # Compare a dynamic value A against static value B
    cond_comparison_timeout<internal>(data_type:type, ab_type:type) := class<internal>(cond_timeout):
        Data<internal>:data_type
        GetA<internal>:type{_(D:data_type):ab_type}
        ABComparison<internal>:type{_(InA:ab_type, InB:ab_type)<decides><transacts>:void}
        B<internal>:ab_type
        Condition<override>():logic = 
            A:ab_type = GetA(Data)
            if(ABComparison[A, B]) then return true else false

    # Waits until a sweep from Sweeper no longer reports Target, e.g. once Target's entity has been removed.
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    cond_sweep_misses_timeout<internal> := class<internal>(cond_timeout):
        Sweeper<internal>:entity
        Displacement<internal>:vector3
        Target<internal>:mesh_component
        Condition<override>():logic =
            var TargetHits:int = 0
            for (Hit : Sweeper.FindSweepHits(Displacement)):
                if (TargetComponent := Hit.TargetMeshHandle.GetComponent[], TargetComponent = Target):
                    set TargetHits += 1
            if (TargetHits = 0) then return true else false

    ABComparisonGtFloat(A:float, B:float)<decides><transacts>:void = A > B
    ABComparisonLtFloat(A:float, B:float)<decides><transacts>:void = A < B

    EntityGetTransformLeftAxis<internal>(Entity:entity):float = Entity.GetGlobalTransform().Translation.Left
    EntityGetTransformUpAxis<internal>(Entity:entity):float = Entity.GetGlobalTransform().Translation.Up
    EntityGetTransformForwardAxis<internal>(Entity:entity):float = Entity.GetGlobalTransform().Translation.Forward

    # Succeeds once Target has turned at least MinAngle radians from the identity rotation.
    cond_turned_timeout<internal> := class<internal>(cond_timeout):
        Target<internal>:entity
        MinAngle<internal>:float
        Condition<override>():logic =
            if (Target.GetLocalTransform().Rotation.GetAngleRadians() >= MinAngle) then true else false

    # Succeeds once Target is at least MinDistance from Start.
    cond_moved_timeout<internal> := class<internal>(cond_timeout):
        Target<internal>:entity
        Start<internal>:vector3
        MinDistance<internal>:float
        Condition<override>():logic =
            if ((Target.GetLocalTransform().Translation - Start).Length() >= MinDistance) then true else false

    # Succeeds once Target has no parent.
    cond_removed_from_parent_timeout<internal> := class<internal>(cond_timeout):
        Target<internal>:entity
        Condition<override>():logic =
            if (Target.GetParent[]) then false else true

    # Succeeds once the speed of Dyn is above Speed, or below it when Above is false. Angular picks the angular speed.
    # A test waits on this, not on one Sleep, before reading a velocity that only a physics step changes. On the New VM
    # a Verse garbage collection often makes the first frame of a test last 0.4 s or more. A short Sleep then ends after
    # that one frame, and physics simulates at most p.MaxPhysicsDeltaTime per frame, so it may not have stepped yet.
    @experimental
    cond_speed_timeout<internal> := class<internal>(cond_timeout):
        # Depends on `/Verse.org/SceneGraph/has_dynamics`, which is gated at `41.00`.
        @available{MinUploadedAtFNVersion := 4100}
        Dyn<internal>:has_dynamics
        Speed<internal>:float
        Above<internal>:logic = true
        Angular<internal>:logic = false
        Condition<override>():logic =
            Velocity:vector3 = if (Angular?) then Dyn.GetAngularVelocity() else Dyn.GetLinearVelocity()
            if (Above?):
                if (Velocity.Length() > Speed) then return true
            else:
                if (Velocity.Length() < Speed) then return true
            return false

    @experimental
    # Depends on `/Verse.org/SceneGraph/has_dynamics`, which is gated at `41.00`.
    @available{MinUploadedAtFNVersion := 4100}
    HasDynamicsGetLinearVelocityLeftAxis<internal>(Dyn:has_dynamics):float = Dyn.GetLinearVelocity().Left
    @experimental
    # Depends on `/Verse.org/SceneGraph/has_dynamics`, which is gated at `41.00`.
    @available{MinUploadedAtFNVersion := 4100}
    HasDynamicsGetLinearVelocityUpAxis<internal>(Dyn:has_dynamics):float = Dyn.GetLinearVelocity().Up
    @experimental
    # Depends on `/Verse.org/SceneGraph/has_dynamics`, which is gated at `41.00`.
    @available{MinUploadedAtFNVersion := 4100}
    HasDynamicsGetLinearVelocityForwardAxis<internal>(Dyn:has_dynamics):float = Dyn.GetLinearVelocity().Forward

    # Succeeds when every component of V is finite and within AbsoluteTolerance of Expected.
    # The IsFinite check makes the result independent of how comparisons with NaN behave.
    IsFiniteAndAlmostEqual<internal>(V:vector3, Expected:vector3, AbsoluteTolerance:float)<decides><computes>:void =
        V.IsFinite[]
        IsAlmostEqual[V, Expected, AbsoluteTolerance]

    ################################################################################################################
    # End Conditional <suspends>
    ################################################################################################################

    @hide_in_editor
    @available{MinUploadedAtFNVersion := 4300}
    test_physics_component<native><epic_internal> := class<final_super><epic_internal>(component):
        
        # Store entities created during tests so we can clean them up
        var TestEntities<epic_internal>:[]entity = array{}

        # For Collision Events
        var TestEventListeners<epic_internal>:[]cancelable = array{}

        # Offset location for where to start testing from
        var LocationOffset<epic_internal>:vector3 = vector3{Forward := 0.0, Left := 0.0, Up := 0.0}

        # For running tests in real time (See: physics_test_visualizer_component)
        @experimental
        RunTest<epic_internal><native_callable>(TestToRun:physics_test, bDoCleanup:logic, ?Offset:vector3 = vector3{Forward := 0.0, Left := 0.0, Up := 0.0})<suspends>:test_physics_result = 
            # TODO: Once ""Script error 3502: Accessing instance member `Test_SetDynamic` from this scope is not yet implemented." is fixed
            # physics_test_func<epic_internal> := type{_()<suspends>:test_physics_result}
            # PhysicsTestMap<epic_internal>:[physics_test]physics_test_func = map{physics_test.Test_SetDynamic => Test_SetDynamic}
            # Instead of case()

            set LocationOffset = Offset

            TestcaseName:string = ToString(TestToRun)
            # bIsRecordingCVD:logic = BeginCVD(TestcaseName, CVDTestcaseTimeoutSeconds)

            var Result:test_physics_result = Fail("RunTest initialization failed")

            case(TestToRun):
                physics_test.Test_SetDynamic => 
                    set Result = Test_SetDynamic()
                physics_test.Test_ApplyLinearImpulse => 
                    set Result = Test_ApplyLinearImpulse()
                physics_test.Test_LUF => 
                    set Result = Test_LUF()
                physics_test.Test_CollisionEvents =>
                    set Result = Test_CollisionEvents()
                physics_test.Test_OverlapEnteredEventFires =>
                    set Result = Test_OverlapEnteredEventFires()
                physics_test.Test_OverlapExitedEventFires =>
                    set Result = Test_OverlapExitedEventFires()
                physics_test.Test_OverlapPerMeshPartScoping =>
                    set Result = Test_OverlapPerMeshPartScoping()
                physics_test.Test_OverlapHitPayload =>
                    set Result = Test_OverlapHitPayload()
                physics_test.Test_FindOverlapHits_MeshParts =>
                    set Result = Test_FindOverlapHits_MeshParts()
                physics_test.Test_FindSweepHits_MeshParts =>
                    set Result = Test_FindSweepHits_MeshParts()
                physics_test.Test_Gravity =>
                    set Result = Test_Gravity()
                physics_test.Test_MaxAngularVelocity => 
                    set Result = Test_MaxAngularVelocity()
                physics_test.Test_SleepType => 
                    set Result = Test_SleepType()
                physics_test.Test_Collision_Material => 
                    set Result = Test_Collision_Material()
                physics_test.Test_UE_Collision_Material => 
                    set Result = Test_UE_Collision_Material()
                physics_test.Test_UE_Collision_Material_PublicAPI_Interaction => 
                    set Result = Test_UE_Collision_Material_PublicAPI_Interaction()
                physics_test.Test_AssociationNOOP => 
                    set Result = Test_AssociationNOOP()
                physics_test.Test_CollisionEventNOOP => 
                    set Result = Test_CollisionEventNOOP()
                physics_test.Test_CollisionEventMeshPartFiltering =>
                    set Result = Test_CollisionEventMeshPartFiltering()
                physics_test.Test_SourceMeshPart_UnsetForComponentQuery =>
                    set Result = Test_SourceMeshPart_UnsetForComponentQuery()
                physics_test.Test_SourceMeshPart_SetForMeshPartOverlapEvent =>
                    set Result = Test_SourceMeshPart_SetForMeshPartOverlapEvent()
                physics_test.Test_SourceMeshPart_SetForMeshPartCollisionEvent =>
                    set Result = Test_SourceMeshPart_SetForMeshPartCollisionEvent()
                physics_test.Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent =>
                    set Result = Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent()
                physics_test.Test_TargetMeshPart_UnsetForOverlapQuery =>
                    set Result = Test_TargetMeshPart_UnsetForOverlapQuery()
                physics_test.Test_TargetMeshParts_MultipleHits =>
                    set Result = Test_TargetMeshParts_MultipleHits()
                physics_test.Test_TargetMeshPart_CollisionExitIsPerPart =>
                    set Result = Test_TargetMeshPart_CollisionExitIsPerPart()
                physics_test.Test_CanAffectNavigation =>
                    set Result = Test_CanAffectNavigation()
                physics_test.Test_CanAffectNavigationIsIndependentOfCollidable =>
                    set Result = Test_CanAffectNavigationIsIndependentOfCollidable()
                physics_test.Test_SetDynamicDoesntDropTransform_Instantiation =>
                    set Result = Test_SetDynamicDoesntDropTransform_Instantiation()
                physics_test.Test_SetDynamicDoesntDropTransform_Teleportation =>
                    set Result = Test_SetDynamicDoesntDropTransform_Teleportation()
                physics_test.Test_CollisionEventsFreeFall =>
                    set Result = Test_CollisionEventsFreeFall()
                physics_test.Test_SameFrameMoveVisibleToOverlapQuery =>
                    set Result = Test_SameFrameMoveVisibleToOverlapQuery()
                physics_test.Test_SameFrameMoveVisibleToSweepQuery =>
                    set Result = Test_SameFrameMoveVisibleToSweepQuery()
                physics_test.Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover =>
                    set Result = Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover()
                physics_test.Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover =>
                    set Result = Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover()
                physics_test.Test_MoverSeesOwnSameFrameAddedExit =>
                    set Result = Test_MoverSeesOwnSameFrameAddedExit()
                physics_test.Test_StationaryListenerSeesPlacedMoverExit =>
                    set Result = Test_StationaryListenerSeesPlacedMoverExit()
                physics_test.Test_LateListenerSeesPlacedMoverExit =>
                    set Result = Test_LateListenerSeesPlacedMoverExit()
                physics_test.Test_FindOverlapHits_DynamicMeshPart_Single =>
                    set Result = Test_FindOverlapHits_DynamicMeshPart_Single()
                physics_test.Test_FindOverlapHits_DynamicMeshParts_Multiple =>
                    set Result = Test_FindOverlapHits_DynamicMeshParts_Multiple()
                physics_test.Test_FindOverlapHits_DynamicMeshPart_AfterRemoval =>
                    set Result = Test_FindOverlapHits_DynamicMeshPart_AfterRemoval()
                physics_test.Test_CollisionEventsStopAfterRemoveFromParent =>
                    set Result = Test_CollisionEventsStopAfterRemoveFromParent()
                physics_test.Test_CollisionEvents_ActorTarget =>
                    set Result = Test_CollisionEvents_ActorTarget()
                physics_test.Test_FindSweepHits_DynamicMeshParts =>
                    set Result = Test_FindSweepHits_DynamicMeshParts()
                physics_test.Test_SetLinearVelocity_NonFinite =>
                    set Result = Test_SetLinearVelocity_NonFinite()
                physics_test.Test_SetAngularVelocity_NonFinite =>
                    set Result = Test_SetAngularVelocity_NonFinite()
                physics_test.Test_ApplyLinearImpulse_NonFinite =>
                    set Result = Test_ApplyLinearImpulse_NonFinite()
                physics_test.Test_ApplyAngularImpulse_NonFinite =>
                    set Result = Test_ApplyAngularImpulse_NonFinite()
                physics_test.Test_ApplyForce_NonFinite =>
                    set Result = Test_ApplyForce_NonFinite()
                physics_test.Test_ApplyTorque_NonFinite =>
                    set Result = Test_ApplyTorque_NonFinite()
                physics_test.Test_Getters_NoBody =>
                    set Result = Test_Getters_NoBody()
                physics_test.Test_Getters_SingleBody =>
                    set Result = Test_Getters_SingleBody()
                physics_test.Test_KinematicBodyIgnoresMotionChanges =>
                    set Result = Test_KinematicBodyIgnoresMotionChanges()
                physics_test.Test_ApplyLinearImpulseAtPosition =>
                    set Result = Test_ApplyLinearImpulseAtPosition()
                physics_test.Test_ApplyForceAtPosition =>
                    set Result = Test_ApplyForceAtPosition()
                physics_test.Test_GetVelocityAtPosition =>
                    set Result = Test_GetVelocityAtPosition()
                physics_test.Test_ApplyLinearImpulseAtPosition_NonFinite =>
                    set Result = Test_ApplyLinearImpulseAtPosition_NonFinite()
                physics_test.Test_ApplyForceAtPosition_NonFinite =>
                    set Result = Test_ApplyForceAtPosition_NonFinite()
                physics_test.Test_MaxLinearVelocity =>
                    set Result = Test_MaxLinearVelocity()
                physics_test.Test_MaxAngularVelocityLimit =>
                    set Result = Test_MaxAngularVelocityLimit()
                physics_test.Test_MaxVelocity_Rejected =>
                    set Result = Test_MaxVelocity_Rejected()
                physics_test.Test_GetCenterOfMassPosition =>
                    set Result = Test_GetCenterOfMassPosition()
                physics_test.Test_SetDynamic_CollidableAndQueryable =>
                    set Result = Test_SetDynamic_CollidableAndQueryable()
                physics_test.Test_SetDynamic_CollidableOnly =>
                    set Result = Test_SetDynamic_CollidableOnly()
                physics_test.Test_SetDynamic_QueryableOnly =>
                    set Result = Test_SetDynamic_QueryableOnly()
                physics_test.Test_SetDynamic_NoCollision =>
                    set Result = Test_SetDynamic_NoCollision()
                physics_test.Test_SetDynamic_QueryableOnly_FlagsAfter =>
                    set Result = Test_SetDynamic_QueryableOnly_FlagsAfter()
                physics_test.Test_SetDynamic_NoCollision_FlagsAfter =>
                    set Result = Test_SetDynamic_NoCollision_FlagsAfter()
                physics_test.Test_Mass_CollidableOnly =>
                    set Result = Test_Mass_CollidableOnly()
                physics_test.Test_Mass_QueryableOnly =>
                    set Result = Test_Mass_QueryableOnly()
                physics_test.Test_Mass_NoCollision =>
                    set Result = Test_Mass_NoCollision()
                physics_test.Test_NoPhysicsBody_UntilDynamic =>
                    set Result = Test_NoPhysicsBody_UntilDynamic()
                physics_test.Test_NoPhysicsBody_UntilCollidable =>
                    set Result = Test_NoPhysicsBody_UntilCollidable()
                physics_test.Test_SameFrameAddVisibleToOverlapQuery =>
                    set Result = Test_SameFrameAddVisibleToOverlapQuery()
                physics_test.Test_SameFrameAddVisibleToSweepQuery =>
                    set Result = Test_SameFrameAddVisibleToSweepQuery()
                physics_test.Test_SameFrameRemoveVisibleToOverlapQuery =>
                    set Result = Test_SameFrameRemoveVisibleToOverlapQuery()
                physics_test.Test_SameFrameRemoveVisibleToSweepQuery =>
                    set Result = Test_SameFrameRemoveVisibleToSweepQuery()
                physics_test.Test_SameFrameAddedChildVisibleToOverlapQuery =>
                    set Result = Test_SameFrameAddedChildVisibleToOverlapQuery()
                physics_test.Test_Handles_EntityHandle =>
                    set Result = Test_Handles_EntityHandle()
                physics_test.Test_Handles_ComponentHandle =>
                    set Result = Test_Handles_ComponentHandle()
                physics_test.Test_Handles_MeshPartHandle =>
                    set Result = Test_Handles_MeshPartHandle()
                physics_test.Test_Handles_MakeMeshPartHandle =>
                    set Result = Test_Handles_MakeMeshPartHandle()
                physics_test.Test_Handles_DummyMeshPartHandle =>
                    set Result = Test_Handles_DummyMeshPartHandle()
                physics_test.Test_Handles_FromSweepQuery =>
                    set Result = Test_Handles_FromSweepQuery()
                physics_test.Test_FindOverlapHits_UsesQueryScale =>
                    set Result = Test_FindOverlapHits_UsesQueryScale()
                physics_test.Test_FindOverlapHits_QueryScaleReplacesEntityScale =>
                    set Result = Test_FindOverlapHits_QueryScaleReplacesEntityScale()
                physics_test.Test_FindSweepHits_UsesQueryScale =>
                    set Result = Test_FindSweepHits_UsesQueryScale()
                physics_test.Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner =>
                    set Result = Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner()
                physics_test.Test_FindOverlapHits_VolumeUsesQueryScale =>
                    set Result = Test_FindOverlapHits_VolumeUsesQueryScale()
                physics_test.Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft =>
                    set Result = Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft()
                physics_test.Test_FindOverlapHits_CapsuleVolumeUsesQueryScale =>
                    set Result = Test_FindOverlapHits_CapsuleVolumeUsesQueryScale()
                physics_test.Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight =>
                    set Result = Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight()
                physics_test.Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps =>
                    set Result = Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps()
                physics_test.Test_FindSweepHits_VolumeUsesQueryScale =>
                    set Result = Test_FindSweepHits_VolumeUsesQueryScale()
                physics_test.Test_FindOverlapHits_NonUniformEntityScale =>
                    set Result = Test_FindOverlapHits_NonUniformEntityScale()
                physics_test.Test_EntityScaleChange_ScalesSphereBody =>
                    set Result = Test_EntityScaleChange_ScalesSphereBody()
                physics_test.Test_EntityScaleChange_ScalesCubeBody =>
                    set Result = Test_EntityScaleChange_ScalesCubeBody()
                _ =>
                    Print("physics_test wasn't added to RunTest. Cannot be tested in real time.")

            # Released before the listener and entity cleanup, so the capture ends on the testcase's own last
            # frame rather than on teardown.
            # A cancelled RunTest never gets here. In an automation run its hold is dropped when the recording runs
            # out of reserved time, and until then later testcases join it instead of starting their own. Outside
            # automation nothing counts that time, so the hold stays.
            #if (bIsRecordingCVD?):
            #    EndCVD(TestcaseName, Result.Success)

            Print("Result: {if(Result.Success?) then "Success" else "Failure"}{if(Result.What <> "") then ": " else ""}{Result.What}")

            # Post Test Execution Cleanup
            for (EventListener : TestEventListeners):
                EventListener.Cancel()

            if(bDoCleanup?):
                for(TestEntity : TestEntities):
                    TestEntity.RemoveFromParent()

            return Result

        @experimental
        Init_Sphere<epic_internal><native_callable>(Sim:entity, Translation:vector3, ?Scale:vector3 = vector3{Left:=1.0,Up:=1.0,Forward:=1.0} ):test_physics_sphere_mesh_component =
            SphereEntity:entity = entity{}
            Transform:transform = transform:
                Translation := Translation
                Scale := Scale
            SphereEntity.SetLocalTransform(Transform)
            SphereMesh:test_physics_sphere_mesh_component = test_physics_sphere_mesh_component{Entity := SphereEntity}
            SphereEntity.AddComponents(array{SphereMesh})
            Sim.AddEntities(array{SphereEntity})
            set TestEntities += array{SphereEntity}
            return SphereMesh

        @experimental
        Init_Ground<epic_internal><native_callable>(Sim:entity, ?Translation:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}, ?Scale:vector3 = vector3{Left:=100.0,Up:=1.0,Forward:=100.0}):test_physics_cube_mesh_component =
            GroundEntity:entity = entity{}
            Transform:transform = transform:
                Translation := Translation
                Scale := Scale
            GroundEntity.SetLocalTransform(Transform)
            CubeMesh:test_physics_cube_mesh_component = test_physics_cube_mesh_component{Entity := GroundEntity}
            GroundEntity.AddComponents(array{CubeMesh})
            Sim.AddEntities(array{GroundEntity})
            set TestEntities += array{GroundEntity}
            return CubeMesh

        @experimental
        Init_LeftRightCube<epic_internal>(Sim:entity, ?Translation:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}, ?Scale:vector3 = vector3{Left:=100.0,Up:=1.0,Forward:=100.0}):left_right_cube_mesh_component =
            GroundEntity:entity = entity{}
            Transform:transform = transform:
                Translation := Translation
                Scale := Scale
            GroundEntity.SetLocalTransform(Transform)
            CubeMesh:left_right_cube_mesh_component = left_right_cube_mesh_component{Entity := GroundEntity}
            GroundEntity.AddComponents(array{CubeMesh})
            Sim.AddEntities(array{GroundEntity})
            set TestEntities += array{GroundEntity}
            return CubeMesh

        # Cube.Cube is 100 units across, so scale 1 is a 100-unit cube.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Init_DynamicCube<epic_internal>(Sim:entity, Translation:vector3, ?Scale:vector3 = vector3{Left:=1.0,Up:=1.0,Forward:=1.0}):test_physics_dynamic_cube_mesh_component =
            CubeEntity:entity = entity{}
            Transform:transform = transform:
                Translation := Translation
                Scale := Scale
            CubeEntity.SetLocalTransform(Transform)

            CubeMesh:test_physics_dynamic_cube_mesh_component = test_physics_dynamic_cube_mesh_component{Entity := CubeEntity}
            CubeEntity.AddComponents(array{CubeMesh})

            Sim.AddEntities(array{CubeEntity})
            set TestEntities += array{CubeEntity}
            return CubeMesh

        # A sweep must hit Expected and resolve its mesh_part, and must not reach Unexpected beyond it.
        # On success What carries the hit count on Expected.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        CheckSweep<epic_internal>(Sweeper:entity, Displacement:vector3, Expected:mesh_component, Unexpected:mesh_component, Context:string):test_physics_result =
            var ExpectedHits:int = 0
            var UnexpectedHits:int = 0
            var PartResolved:logic = false

            for (Hit : Sweeper.FindSweepHits(Displacement)):
                if:
                    TargetComponent := Hit.TargetMeshHandle.GetComponent[]
                then:
                    if (TargetComponent = Expected):
                        set ExpectedHits += 1
                        if:
                            TargetPart := Hit.TargetMeshHandle.GetMeshPart[]
                            DynamicPart := test_physics_dynamic_cube_part[TargetPart]
                        then:
                            set PartResolved = true

                    if (TargetComponent = Unexpected):
                        set UnexpectedHits += 1

            if (ExpectedHits = 0) then return Fail("{Context}: no sweep hit on the expected dynamic cube")
            if (not PartResolved?) then return Fail("{Context}: the sweep hit named no mesh_part")
            if (UnexpectedHits > 0) then return Fail("{Context}: blocking should stop the sweep, got {ExpectedHits} expected and {UnexpectedHits} beyond it")

            return Succeed(?AdditionalInfo := "{ExpectedHits}")

        # Epsilon is loosened from 0.01 because a box at rest on a slab still jitters above it.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        AwaitDynamicRest<epic_internal>(Part:mesh_part, TimeoutSeconds:float)<suspends>:logic =
            if(PartDyn := has_dynamics[Part]):
                Cond := cond_rest_timeout:
                    Dyn := PartDyn
                    Timeout := TimeoutSeconds
                    Epsilon := 1.0
                return Cond.Await()
            return false

        # Waits until the speed of Part is above Threshold, or below it when Above is false, for at most
        # PhysicsResultTimeoutSeconds. The caller's own check runs after it, so a timeout still fails with the real
        # values. See cond_speed_timeout for why a single Sleep is not enough.
        @experimental
        # Depends on `/Verse.org/SceneGraph/has_dynamics`, which is gated at `41.00`.
        @available{MinUploadedAtFNVersion := 4100}
        AwaitSpeed<private>(Part:has_dynamics, Threshold:float, ?Above:logic = true, ?Angular:logic = false)<suspends>:void =
            Cond := cond_speed_timeout:
                Timeout := PhysicsResultTimeoutSeconds
                Dyn := Part
                Speed := Threshold
                Above := Above
                Angular := Angular
            Cond.Await()

        # Waits until the global Up of Target is above Threshold, or below it when Above is false, for at most
        # PhysicsResultTimeoutSeconds. Same reason as AwaitSpeed.
        @experimental
        AwaitUp<private>(Target:entity, Threshold:float, ?Above:logic = true)<suspends>:void =
            if (Above?):
                RiseCond := cond_comparison_timeout(entity, float):
                    Timeout := PhysicsResultTimeoutSeconds
                    Data := Target
                    GetA := EntityGetTransformUpAxis
                    ABComparison := ABComparisonGtFloat
                    B := Threshold
                RiseCond.Await()
            else:
                FallCond := cond_comparison_timeout(entity, float):
                    Timeout := PhysicsResultTimeoutSeconds
                    Data := Target
                    GetA := EntityGetTransformUpAxis
                    ABComparison := ABComparisonLtFloat
                    B := Threshold
                FallCond.Await()

        # ----------------------------------------------------------------------
        # Tests
        # ----------------------------------------------------------------------

        # When a mesh_part has has_dynamics but no bodies or has_collision but no shapes, do those API's correctly NO-OP?
        @experimental
        Test_AssociationNOOP<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                NOOPEntity:entity = entity{}
                Transform:transform = transform:
                    Translation := LocationOffset
                NOOPEntity.SetLocalTransform(Transform)
                Mesh:association_noop_cube_mesh_component = association_noop_cube_mesh_component{Entity := NOOPEntity}
                NOOPEntity.AddComponents(array{Mesh})
                Sim.AddEntities(array{NOOPEntity})
                set TestEntities += array{NOOPEntity}
                # Run
                if:
                    ShapesCol := has_collision[Mesh.Shapes]
                    ShapesDyn := has_dynamics[Mesh.Shapes]
                    BodiesCol := has_collision[Mesh.Bodies]
                    BodiesDyn := has_dynamics[Mesh.Bodies]
                then:
                    # has_dynamics
                    
                    # Mesh.Shapes has no bodies, but does have has_dynamics. SetDynamic should NO-OP
                    block:
                        ShapesDyn.SetDynamic(true)
                        BodiesGetDynamic:logic = BodiesDyn.GetDynamic() # Should be false because ShapesDyn.SetDynamic(true) should NO-OP
                        if (BodiesGetDynamic = true) then return Fail("ShapesDyn.SetDynamic(true) didn't NO-OP")

                    # Mesh.Bodies has associated bodies and so can SetDynamic successfully
                    block:
                        BodiesDyn.SetDynamic(true)
                        BodiesGetDynamic:logic = BodiesDyn.GetDynamic() # Should be true because BodiesDyn.SetDynamic(true) shouldn't NO-OP
                        if (BodiesGetDynamic = false) then return Fail("BodiesDyn.SetDynamic(true) NO-OP'd when it shouldn't have")

                    # Mesh.Shapes shouldn't be able to observe that successful BodiesDyn.SetDynamic(true), as Mesh.Shapes has no associated bodies
                    block:
                        ShapesGetDynamic:logic = ShapesDyn.GetDynamic() # Should be false because Mesh.Shapes has no associated bodies. No bodies = not dynamic
                        if (ShapesGetDynamic = true) then return Fail("ShapesDyn.GetDynamic() didn't NO-OP")

                    # has_collision

                    # Mesh.Bodies has no shapes, but does have has_collision. SetCollidable should NO-OP
                    block:
                        BodiesCol.SetCollidable(false)
                        ShapesGetCollidable:logic = ShapesCol.GetCollidable() # Should be true because BodiesCol.SetCollidable(false) should NO-OP
                        if (ShapesGetCollidable = false) then return Fail("BodiesCol.SetCollidable(false) didn't NO-OP")

                    # Mesh.Bodies shouldn't be able to observe collidability, as Mesh.Bodies has no associated shapes
                    block:
                        BodiesGetCollidable:logic = BodiesCol.GetCollidable() # Should be false because Mesh.Bodies has no associated shapes. No shapes = not collidable
                        if (BodiesGetCollidable = true) then return Fail("BodiesCol.GetCollidable() didn't NO-OP")

                    # Mesh.Shapes has associated shapes and so can SetCollidable successfully
                    block:
                        ShapesCol.SetCollidable(false)
                        ShapesGetCollidable:logic = ShapesCol.GetCollidable() # Should be false because ShapesCol.SetCollidable(false) shouldn't NO-OP
                        if (ShapesGetCollidable = true) then return Fail("ShapesCol.SetCollidable(false) NO-OP'd when it shouldn't have")
                else:
                    return Fail("association_noop_cube_mesh_component doesn't have expected Mesh Parts")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # has_dynamics
        # ----------------------------------------------------------------------

        @experimental
        Test_SetDynamic<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                StartingPos:vector3 = vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartingPos)
                GroundMesh := Init_Ground(Sim, ?Translation:=LocationOffset)
                # Run
                SphereMesh.Body.SetDynamic(true)
                if (SphereMesh.Body.GetDynamic() = false) then return Fail("SphereMesh.Body.SetDynamic(true) didn't set dynamic to true")
                Sleep(0.5) 
                if (SphereMesh.Entity.GetLocalTransform().Translation.Up >= StartingPos.Up) then return Fail("Sphere isn't falling")
                Sleep(2.0)
                if (SphereMesh.Entity.GetLocalTransform().Translation.Up < GroundMesh.Entity.GetLocalTransform().Translation.Up) then return Fail("Sphere fell through the ground")
                return Succeed(?AdditionalInfo := "Final sphere position: {SphereMesh.Entity.GetLocalTransform().Translation}")
            return Fail("Failed to find simulation entity")

        @experimental
        Test_ApplyLinearImpulse<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                StartingPos:vector3 = vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset
                Impulse:vector3 = vector3{Left:=0.0,Up:=1000.0,Forward:=0.0}
                SphereMesh := Init_Sphere(Sim, StartingPos)
                GroundMesh := Init_Ground(Sim, ?Translation:=LocationOffset)
                # Run
                SphereMesh.Body.SetDynamic(true)
                if (SphereMesh.Body.GetDynamic() = false) then return Fail("SphereMesh.Body.SetDynamic(true) didn't set dynamic to true")
                SphereMesh.Body.ApplyLinearImpulse(Impulse)
                AwaitUp(SphereMesh.Entity, SphereMesh.Entity.GetGlobalTransform().Translation.Up + ApplyLinearImpulseMinRise)
                FinalPos:vector3 = SphereMesh.Entity.GetLocalTransform().Translation
                Rise:float = FinalPos.Up - StartingPos.Up
                if (Rise < ApplyLinearImpulseMinRise) then return Fail("Sphere didn't travel upwards when upwards impulse of {Impulse} was applied. Started at translation {StartingPos}, now at {FinalPos}. Rose {Rise}, expected at least {ApplyLinearImpulseMinRise}")
                return Succeed(?AdditionalInfo := "Final sphere position: {FinalPos}. Rose {Rise}")
            return Fail("Failed to find simulation entity")

        # Make sure physics' API's move in accordance to UEFN'S Left-Up-Forward right-handed coordinate system
        @experimental
        Test_LUF<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMeshA := Init_Sphere(Sim, vector3{Left:=0.0,Up:=0.0,Forward:=0.0} + LocationOffset) # Dynamic, will move through physics 
                SphereMeshB := Init_Sphere(Sim, vector3{Left:=500.0,Up:=0.0,Forward:=0.0} + LocationOffset) # Static, will move through teleportation. Will be checked against SphereA to see if physics is moving the same way
                SphereA := SphereMeshA.Entity
                SphereB := SphereMeshB.Entity
                SphereAStartingTransform := SphereA.GetLocalTransform()
                SphereBStartingTransform := SphereB.GetLocalTransform()
                SphereMeshA.Body.SetDynamic(true)
                SphereMeshA.Body.SetGravityEnabled(false)
                # Run
                UnitVectors:[]vector3 = array{vector3{Left:=1.0,Up:=0.0,Forward:=0.0}, vector3{Left:=0.0,Up:=1.0,Forward:=0.0}, vector3{Left:=0.0,Up:=0.0,Forward:=1.0}}
                AngularTests:[]string = array{"SetAngularVelocity", "ApplyAngularImpulse", "ApplyTorque"}
                LinearTests:[]string = array{"SetLinearVelocity", "ApplyLinearImpulse", "ApplyForce"}
                
                Tests:[]string = AngularTests + LinearTests
                for:
                    TestNumber := 0..Tests.Length-1
                    Test := Tests[TestNumber]
                    Direction : UnitVectors
                do:
                    IsAngularTest:logic = if(TestNumber < AngularTests.Length) then true else false
                    case(Test):
                        "SetAngularVelocity" => SphereMeshA.Body.SetAngularVelocity(Direction * 0.5)
                        "ApplyAngularImpulse" => SphereMeshA.Body.ApplyAngularImpulse(Direction * 10.0)
                        "ApplyTorque" => SphereMeshA.Body.ApplyTorque(Direction * 500.0)
                        "SetLinearVelocity" => SphereMeshA.Body.SetLinearVelocity(Direction * 1.0)
                        "ApplyLinearImpulse" => SphereMeshA.Body.ApplyLinearImpulse(Direction * 100.0)
                        "ApplyForce" => SphereMeshA.Body.ApplyForce(Direction * 10000.0)
                        _ => {}
                    # UE-384013: wait for a small turn or move, not a set number of frames. How far the sphere gets
                    # in N frames depends on the frame rate: 101 frames on a 30 Hz server turned it past 90 degrees
                    # about Up, where GetEulerRadians reports the turn on Left and Forward instead.
                    if (IsAngularTest?):
                        TurnCond := cond_turned_timeout:
                            Timeout := PhysicsResultTimeoutSeconds
                            Target := SphereA
                            MinAngle := LUFMinTurnRadians
                        TurnCond.Await()
                        ARotation := SphereA.GetLocalTransform().Rotation
                        AAngle := ARotation.GetAngleRadians()
                        if (AAngle < LUFMinTurnRadians) then return Fail("{Test} didn't turn the sphere {LUFMinTurnRadians} radians within {PhysicsResultTimeoutSeconds} seconds. Physics API rotated: {ARotation}")
                        # Turn B by the same angle about Direction with the UEFN API. Both must turn about one axis.
                        BTurn := Direction * AAngle
                        SphereB.SetLocalTransform(transform{Translation := SphereBStartingTransform.Translation, Rotation := MakeRotationFromEulerRadians(BTurn.Left, BTurn.Up, BTurn.Forward), Scale := SphereBStartingTransform.Scale})
                        BRotation := SphereB.GetLocalTransform().Rotation
                        if (not IsAlmostEqual[ARotation.GetAxis(), BRotation.GetAxis(), UE_KINDA_SMALL_NUMBER]) then return Fail("{Test} didn't rotate correctly. Physics API rotated: {ARotation}. UEFN API rotated: {BRotation}")
                    else:
                        MoveCond := cond_moved_timeout:
                            Timeout := PhysicsResultTimeoutSeconds
                            Target := SphereA
                            Start := SphereAStartingTransform.Translation
                            MinDistance := LUFMinMoveCentimeters
                        MoveCond.Await()
                        AFinalTranslation:vector3 = SphereA.GetLocalTransform().Translation - SphereAStartingTransform.Translation
                        ADistance:float = AFinalTranslation.Length()
                        if (ADistance < LUFMinMoveCentimeters) then return Fail("{Test} didn't move the sphere {LUFMinMoveCentimeters} cm within {PhysicsResultTimeoutSeconds} seconds. Physics API moved: {AFinalTranslation}")
                        # Move B by the same distance along Direction with the UEFN API. Both must move the same way.
                        SphereB.SetLocalTransform(transform{Translation := SphereBStartingTransform.Translation + Direction * ADistance, Rotation := SphereBStartingTransform.Rotation, Scale := SphereBStartingTransform.Scale})
                        BFinalTranslation:vector3 = SphereB.GetLocalTransform().Translation - SphereBStartingTransform.Translation
                        if (not IsAlmostEqual[AFinalTranslation.MakeUnitVector(), BFinalTranslation.MakeUnitVector(), UE_KINDA_SMALL_NUMBER]) then return Fail("{Test} didn't move correctly. Physics API moved: {AFinalTranslation}. UEFN API moved: {BFinalTranslation}")
                    # Reset
                    SphereA.SetLocalTransform(SphereAStartingTransform)
                    SphereB.SetLocalTransform(SphereBStartingTransform)
                    SphereMeshA.Body.SetLinearVelocity(vector3{Left:=0.0,Up:=0.0,Forward:=0.0})
                    SphereMeshA.Body.SetAngularVelocity(vector3{Left:=0.0,Up:=0.0,Forward:=0.0})
                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: spawns a dynamic sphere with gravity disabled, so its velocity changes only through the test.
        # LeftOffset moves the sphere along Left, so that a test can spawn more than one sphere.
        @experimental
        Init_DynamicSphereWithoutGravity<epic_internal>(Sim:entity, ?LeftOffset:float = 0.0):test_physics_sphere_mesh_component =
            SphereMesh := Init_Sphere(Sim, vector3{Left:=LeftOffset,Up:=150.0,Forward:=0.0} + LocationOffset)
            SphereMesh.Body.SetDynamic(true)
            SphereMesh.Body.SetGravityEnabled(false)
            return SphereMesh

        # UE-393168: spawns a sphere with Collidable and Queryable set on its mesh_component before the sphere enters
        # the simulation, so that its physics body is created with those settings
        @experimental
        Init_SphereWithCollisionFlags<epic_internal>(Sim:entity, Translation:vector3, Collidable:logic, Queryable:logic):test_physics_sphere_mesh_component =
            SphereEntity:entity = entity{}
            SphereEntity.SetLocalTransform(transform{Translation := Translation})
            SphereMesh:test_physics_sphere_mesh_component = test_physics_sphere_mesh_component{Entity := SphereEntity}
            set SphereMesh.Collidable = Collidable
            set SphereMesh.Queryable = Queryable
            SphereEntity.AddComponents(array{SphereMesh})
            Sim.AddEntities(array{SphereEntity})
            set TestEntities += array{SphereEntity}
            return SphereMesh

        # UE-397945: SetLinearVelocity must ignore a NaN or Inf input and keep the last valid velocity.
        @experimental
        Test_SetLinearVelocity_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ValidVelocity:vector3 = vector3{Left:=1.0,Up:=2.0,Forward:=3.0}
                # Run
                # Each check reads the velocity in the same frame as the set, so the solver never steps with an
                # invalid velocity. The valid velocity is set again after each check, so the checks are independent.
                SphereMesh.Body.SetLinearVelocity(ValidVelocity)
                ValidResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[ValidResult, ValidVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("SetLinearVelocity({ValidVelocity}) didn't set the velocity. Got {ValidResult}")

                for (InvalidVelocity : NonFiniteTestVectors):
                    SphereMesh.Body.SetLinearVelocity(InvalidVelocity)
                    Result:vector3 = SphereMesh.Body.GetLinearVelocity()
                    SphereMesh.Body.SetLinearVelocity(ValidVelocity)
                    if (not IsFiniteAndAlmostEqual[Result, ValidVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("SetLinearVelocity({InvalidVelocity}) changed the velocity. Expected {ValidVelocity}, got {Result}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: SetAngularVelocity must ignore a NaN or Inf input and keep the last valid angular velocity.
        @experimental
        Test_SetAngularVelocity_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ValidVelocity:vector3 = vector3{Left:=1.0,Up:=2.0,Forward:=3.0}
                # Run
                # Each check reads the angular velocity in the same frame as the set, so the solver never steps with an
                # invalid value. The valid value is set again after each check, so the checks are independent.
                SphereMesh.Body.SetAngularVelocity(ValidVelocity)
                ValidResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[ValidResult, ValidVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("SetAngularVelocity({ValidVelocity}) didn't set the angular velocity. Got {ValidResult}")

                for (InvalidVelocity : NonFiniteTestVectors):
                    SphereMesh.Body.SetAngularVelocity(InvalidVelocity)
                    Result:vector3 = SphereMesh.Body.GetAngularVelocity()
                    SphereMesh.Body.SetAngularVelocity(ValidVelocity)
                    if (not IsFiniteAndAlmostEqual[Result, ValidVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("SetAngularVelocity({InvalidVelocity}) changed the angular velocity. Expected {ValidVelocity}, got {Result}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: ApplyLinearImpulse must ignore a NaN or Inf input.
        # The sphere starts at rest each time, so any change in its velocity shows that the impulse was applied.
        @experimental
        Test_ApplyLinearImpulse_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                # Run
                # A valid impulse must change the velocity. Otherwise the checks below cannot detect an applied impulse.
                SphereMesh.Body.ApplyLinearImpulse(vector3{Left:=0.0,Up:=100.0,Forward:=0.0})
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER)
                ValidResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (ValidResult.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyLinearImpulse with a valid impulse didn't change the velocity")

                for (InvalidImpulse : NonFiniteTestVectors):
                    SphereMesh.Body.SetLinearVelocity(ZeroVector)
                    SphereMesh.Body.ApplyLinearImpulse(InvalidImpulse)
                    Sleep(NonFiniteApplyWaitSeconds)
                    Result:vector3 = SphereMesh.Body.GetLinearVelocity()
                    if (not IsFiniteAndAlmostEqual[Result, ZeroVector, UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyLinearImpulse({InvalidImpulse}) changed the velocity. Expected {ZeroVector}, got {Result}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: ApplyAngularImpulse must ignore a NaN or Inf input.
        # The sphere starts at rest each time, so any change in its angular velocity shows that the impulse was applied.
        @experimental
        Test_ApplyAngularImpulse_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                # Run
                # A valid impulse must change the angular velocity. Otherwise the checks below cannot detect an applied impulse.
                SphereMesh.Body.ApplyAngularImpulse(vector3{Left:=0.0,Up:=10.0,Forward:=0.0})
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER, ?Angular := true)
                ValidResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (ValidResult.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyAngularImpulse with a valid impulse didn't change the angular velocity")

                for (InvalidImpulse : NonFiniteTestVectors):
                    SphereMesh.Body.SetAngularVelocity(ZeroVector)
                    SphereMesh.Body.ApplyAngularImpulse(InvalidImpulse)
                    Sleep(NonFiniteApplyWaitSeconds)
                    Result:vector3 = SphereMesh.Body.GetAngularVelocity()
                    if (not IsFiniteAndAlmostEqual[Result, ZeroVector, UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyAngularImpulse({InvalidImpulse}) changed the angular velocity. Expected {ZeroVector}, got {Result}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: ApplyForce must ignore a NaN or Inf input.
        # The sphere starts at rest each time, so any change in its velocity shows that the force was applied.
        @experimental
        Test_ApplyForce_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                # Run
                # A valid force must change the velocity. Otherwise the checks below cannot detect an applied force.
                SphereMesh.Body.ApplyForce(vector3{Left:=0.0,Up:=10000.0,Forward:=0.0})
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER)
                ValidResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (ValidResult.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyForce with a valid force didn't change the velocity")

                for (InvalidForce : NonFiniteTestVectors):
                    SphereMesh.Body.SetLinearVelocity(ZeroVector)
                    SphereMesh.Body.ApplyForce(InvalidForce)
                    Sleep(NonFiniteApplyWaitSeconds)
                    Result:vector3 = SphereMesh.Body.GetLinearVelocity()
                    if (not IsFiniteAndAlmostEqual[Result, ZeroVector, UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyForce({InvalidForce}) changed the velocity. Expected {ZeroVector}, got {Result}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: ApplyTorque must ignore a NaN or Inf input.
        # The sphere starts at rest each time, so any change in its angular velocity shows that the torque was applied.
        @experimental
        Test_ApplyTorque_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                # Run
                # A valid torque must change the angular velocity. Otherwise the checks below cannot detect an applied torque.
                SphereMesh.Body.ApplyTorque(vector3{Left:=0.0,Up:=500.0,Forward:=0.0})
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER, ?Angular := true)
                ValidResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (ValidResult.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyTorque with a valid torque didn't change the angular velocity")

                for (InvalidTorque : NonFiniteTestVectors):
                    SphereMesh.Body.SetAngularVelocity(ZeroVector)
                    SphereMesh.Body.ApplyTorque(InvalidTorque)
                    Sleep(NonFiniteApplyWaitSeconds)
                    Result:vector3 = SphereMesh.Body.GetAngularVelocity()
                    if (not IsFiniteAndAlmostEqual[Result, ZeroVector, UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyTorque({InvalidTorque}) changed the angular velocity. Expected {ZeroVector}, got {Result}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: the has_dynamics getters must return NaN for a mesh part with no associated physics body, and a
        # finite value for a mesh part with a body.
        @experimental
        Test_Getters_NoBody<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                NoBodyEntity:entity = entity{}
                Transform:transform = transform:
                    Translation := LocationOffset
                NoBodyEntity.SetLocalTransform(Transform)
                Mesh:association_noop_cube_mesh_component = association_noop_cube_mesh_component{Entity := NoBodyEntity}
                NoBodyEntity.AddComponents(array{Mesh})
                Sim.AddEntities(array{NoBodyEntity})
                set TestEntities += array{NoBodyEntity}
                # Run
                # Mesh.Shapes has has_dynamics but no associated body. Mesh.Bodies has an associated body.
                if:
                    ShapesDyn := has_dynamics[Mesh.Shapes]
                    BodiesDyn := has_dynamics[Mesh.Bodies]
                then:
                    BodiesDyn.SetDynamic(true)

                    ShapesMass:float = ShapesDyn.GetMass()
                    if (ShapesMass.IsFinite[]) then return Fail("GetMass on a mesh part without a body returned {ShapesMass}. Expected NaN")
                    BodiesMass:float = BodiesDyn.GetMass()
                    if (not (BodiesMass.IsFinite[] and BodiesMass > 0.0)) then return Fail("GetMass on a mesh part with a body returned {BodiesMass}. Expected a finite value greater than zero")

                    ShapesVelocity:vector3 = ShapesDyn.GetLinearVelocity()
                    if (ShapesVelocity.Left.IsFinite[] or ShapesVelocity.Up.IsFinite[] or ShapesVelocity.Forward.IsFinite[]) then return Fail("GetLinearVelocity on a mesh part without a body returned {ShapesVelocity}. Expected NaN in all components")
                    BodiesVelocity:vector3 = BodiesDyn.GetLinearVelocity()
                    if (not BodiesVelocity.IsFinite[]) then return Fail("GetLinearVelocity on a mesh part with a body returned {BodiesVelocity}. Expected a finite value")

                    ShapesAngularVelocity:vector3 = ShapesDyn.GetAngularVelocity()
                    if (ShapesAngularVelocity.Left.IsFinite[] or ShapesAngularVelocity.Up.IsFinite[] or ShapesAngularVelocity.Forward.IsFinite[]) then return Fail("GetAngularVelocity on a mesh part without a body returned {ShapesAngularVelocity}. Expected NaN in all components")
                    BodiesAngularVelocity:vector3 = BodiesDyn.GetAngularVelocity()
                    if (not BodiesAngularVelocity.IsFinite[]) then return Fail("GetAngularVelocity on a mesh part with a body returned {BodiesAngularVelocity}. Expected a finite value")

                    ShapesVelocityAtPosition:vector3 = ShapesDyn.GetVelocityAtPosition(LocationOffset)
                    if (ShapesVelocityAtPosition.Left.IsFinite[] or ShapesVelocityAtPosition.Up.IsFinite[] or ShapesVelocityAtPosition.Forward.IsFinite[]) then return Fail("GetVelocityAtPosition on a mesh part without a body returned {ShapesVelocityAtPosition}. Expected NaN in all components")
                    BodiesVelocityAtPosition:vector3 = BodiesDyn.GetVelocityAtPosition(LocationOffset)
                    if (not BodiesVelocityAtPosition.IsFinite[]) then return Fail("GetVelocityAtPosition on a mesh part with a body returned {BodiesVelocityAtPosition}. Expected a finite value")

                    # A max velocity can be Inf, so the checks for a mesh part without a body test for NaN explicitly
                    ShapesMaxLinearVelocity:float = ShapesDyn.GetMaxLinearVelocity()
                    if (ShapesMaxLinearVelocity.IsFinite[] or ShapesMaxLinearVelocity = Inf) then return Fail("GetMaxLinearVelocity on a mesh part without a body returned {ShapesMaxLinearVelocity}. Expected NaN")
                    BodiesMaxLinearVelocity:float = BodiesDyn.GetMaxLinearVelocity()
                    if (BodiesMaxLinearVelocity <> Inf) then return Fail("GetMaxLinearVelocity on a mesh part with a body returned {BodiesMaxLinearVelocity}. Expected Inf, because there is no limit by default")

                    ShapesMaxAngularVelocity:float = ShapesDyn.GetMaxAngularVelocity()
                    if (ShapesMaxAngularVelocity.IsFinite[] or ShapesMaxAngularVelocity = Inf) then return Fail("GetMaxAngularVelocity on a mesh part without a body returned {ShapesMaxAngularVelocity}. Expected NaN")
                    BodiesMaxAngularVelocity:float = BodiesDyn.GetMaxAngularVelocity()
                    if (not (BodiesMaxAngularVelocity.IsFinite[] and BodiesMaxAngularVelocity > 0.0)) then return Fail("GetMaxAngularVelocity on a mesh part with a body returned {BodiesMaxAngularVelocity}. Expected the finite default from the physics settings of the project")

                    ShapesCenterOfMassPosition:vector3 = ShapesDyn.GetCenterOfMassPosition()
                    if (ShapesCenterOfMassPosition.Left.IsFinite[] or ShapesCenterOfMassPosition.Up.IsFinite[] or ShapesCenterOfMassPosition.Forward.IsFinite[]) then return Fail("GetCenterOfMassPosition on a mesh part without a body returned {ShapesCenterOfMassPosition}. Expected NaN in all components")
                    BodiesCenterOfMassPosition:vector3 = BodiesDyn.GetCenterOfMassPosition()
                    if (not BodiesCenterOfMassPosition.IsFinite[]) then return Fail("GetCenterOfMassPosition on a mesh part with a body returned {BodiesCenterOfMassPosition}. Expected a finite value")

                    return Succeed()
                return Fail("Mesh.Shapes or Mesh.Bodies doesn't implement has_dynamics")
            return Fail("Failed to find simulation entity")

        # UE-397945: for a mesh part with one physics body, the has_dynamics getters must return the values of that body.
        @experimental
        Test_Getters_SingleBody<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                Mass:float = 50.0
                LinearVelocity:vector3 = vector3{Left:=1.0,Up:=2.0,Forward:=3.0}
                AngularVelocity:vector3 = vector3{Left:=0.5,Up:=-1.0,Forward:=1.5}
                # Run
                # All reads are in the same frame as the sets, so the solver does not change the values first
                SphereMesh.Body.SetMassOverride(Mass)
                SphereMesh.Body.SetLinearVelocity(LinearVelocity)
                SphereMesh.Body.SetAngularVelocity(AngularVelocity)

                MassResult:float = SphereMesh.Body.GetMass()
                if (not (MassResult.IsFinite[] and Abs(MassResult - Mass) <= UE_KINDA_SMALL_NUMBER)) then return Fail("GetMass returned {MassResult}. Expected {Mass}")

                LinearVelocityResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[LinearVelocityResult, LinearVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("GetLinearVelocity returned {LinearVelocityResult}. Expected {LinearVelocity}")

                AngularVelocityResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[AngularVelocityResult, AngularVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("GetAngularVelocity returned {AngularVelocityResult}. Expected {AngularVelocity}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397945: the has_dynamics functions that change motion must have no effect on a kinematic body
        @experimental
        Test_KinematicBodyIgnoresMotionChanges<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_Sphere(Sim, vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset)
                SphereMesh.Body.SetDynamic(false)
                if (SphereMesh.Body.GetDynamic()?) then return Fail("GetDynamic returned true after SetDynamic(false)")
                StartLinearVelocity:vector3 = SphereMesh.Body.GetLinearVelocity()
                StartAngularVelocity:vector3 = SphereMesh.Body.GetAngularVelocity()
                # Run
                SphereMesh.Body.SetLinearVelocity(vector3{Left:=1.0,Up:=2.0,Forward:=3.0})
                LinearVelocityAfterSet:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[LinearVelocityAfterSet, StartLinearVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("SetLinearVelocity changed the velocity of a kinematic body from {StartLinearVelocity} to {LinearVelocityAfterSet}")

                SphereMesh.Body.SetAngularVelocity(vector3{Left:=0.5,Up:=-1.0,Forward:=1.5})
                AngularVelocityAfterSet:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[AngularVelocityAfterSet, StartAngularVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("SetAngularVelocity changed the angular velocity of a kinematic body from {StartAngularVelocity} to {AngularVelocityAfterSet}")

                SphereMesh.Body.ApplyLinearImpulse(vector3{Left:=0.0,Up:=100.0,Forward:=0.0})
                Sleep(NonFiniteApplyWaitSeconds)
                LinearVelocityAfterImpulse:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[LinearVelocityAfterImpulse, StartLinearVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyLinearImpulse changed the velocity of a kinematic body from {StartLinearVelocity} to {LinearVelocityAfterImpulse}")

                # The position is away from the center of the sphere, so a dynamic body would also start to rotate
                OffCenterPosition:vector3 = SphereMesh.Entity.GetGlobalTransform().Translation + vector3{Left:=0.0,Up:=0.0,Forward:=40.0}
                SphereMesh.Body.ApplyLinearImpulseAtPosition(vector3{Left:=0.0,Up:=100.0,Forward:=0.0}, OffCenterPosition)
                Sleep(NonFiniteApplyWaitSeconds)
                LinearVelocityAfterImpulseAtPosition:vector3 = SphereMesh.Body.GetLinearVelocity()
                AngularVelocityAfterImpulseAtPosition:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (not (IsFiniteAndAlmostEqual[LinearVelocityAfterImpulseAtPosition, StartLinearVelocity, UE_KINDA_SMALL_NUMBER] and IsFiniteAndAlmostEqual[AngularVelocityAfterImpulseAtPosition, StartAngularVelocity, UE_KINDA_SMALL_NUMBER])) then return Fail("ApplyLinearImpulseAtPosition changed the motion of a kinematic body. Velocity {LinearVelocityAfterImpulseAtPosition}, angular velocity {AngularVelocityAfterImpulseAtPosition}")

                SphereMesh.Body.ApplyForceAtPosition(vector3{Left:=0.0,Up:=10000.0,Forward:=0.0}, OffCenterPosition)
                Sleep(NonFiniteApplyWaitSeconds)
                LinearVelocityAfterForceAtPosition:vector3 = SphereMesh.Body.GetLinearVelocity()
                AngularVelocityAfterForceAtPosition:vector3 = SphereMesh.Body.GetAngularVelocity()
                if (not (IsFiniteAndAlmostEqual[LinearVelocityAfterForceAtPosition, StartLinearVelocity, UE_KINDA_SMALL_NUMBER] and IsFiniteAndAlmostEqual[AngularVelocityAfterForceAtPosition, StartAngularVelocity, UE_KINDA_SMALL_NUMBER])) then return Fail("ApplyForceAtPosition changed the motion of a kinematic body. Velocity {LinearVelocityAfterForceAtPosition}, angular velocity {AngularVelocityAfterForceAtPosition}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397166: ApplyLinearImpulseAtPosition must have the same effect as ApplyLinearImpulse plus the
        # ApplyAngularImpulse that the impulse causes about the center of mass. An impulse at the center of mass must not
        # cause rotation. The test uses the origin of the sphere entity as the center of mass of the sphere.
        @experimental
        Test_ApplyLinearImpulseAtPosition<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                # The impulse has no Left component, so the spheres do not move toward each other
                SphereAtPosition := Init_DynamicSphereWithoutGravity(Sim)
                SphereReference := Init_DynamicSphereWithoutGravity(Sim, ?LeftOffset := 2.0 * DynamicSphereRowPitch)
                SphereAtCenter := Init_DynamicSphereWithoutGravity(Sim, ?LeftOffset := 4.0 * DynamicSphereRowPitch)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                Impulse:vector3 = vector3{Left:=0.0,Up:=100.0,Forward:=30.0}
                # The position of the impulse relative to the center of mass, in centimeters
                Offset:vector3 = vector3{Left:=20.0,Up:=0.0,Forward:=40.0}
                # Run
                SphereAtPosition.Body.ApplyLinearImpulseAtPosition(Impulse, SphereAtPosition.Entity.GetGlobalTransform().Translation + Offset)
                SphereReference.Body.ApplyLinearImpulse(Impulse)
                # The angular impulse is in kg m^2/s, so the offset is converted to meters
                SphereReference.Body.ApplyAngularImpulse(CrossProduct(Offset / 100.0, Impulse))
                SphereAtCenter.Body.ApplyLinearImpulseAtPosition(Impulse, SphereAtCenter.Entity.GetGlobalTransform().Translation)
                # The three spheres step together, so once the reference sphere turns, the others have their results too
                AwaitSpeed(SphereReference.Body, UE_KINDA_SMALL_NUMBER, ?Angular := true)

                ExpectedLinearVelocity:vector3 = SphereReference.Body.GetLinearVelocity()
                ExpectedAngularVelocity:vector3 = SphereReference.Body.GetAngularVelocity()
                if (ExpectedAngularVelocity.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyAngularImpulse didn't change the angular velocity of the reference sphere")

                LinearVelocity:vector3 = SphereAtPosition.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[LinearVelocity, ExpectedLinearVelocity, AtPositionVelocityTolerance]) then return Fail("ApplyLinearImpulseAtPosition gave the velocity {LinearVelocity}. Expected {ExpectedLinearVelocity}")
                AngularVelocity:vector3 = SphereAtPosition.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[AngularVelocity, ExpectedAngularVelocity, AtPositionVelocityTolerance]) then return Fail("ApplyLinearImpulseAtPosition gave the angular velocity {AngularVelocity}. Expected {ExpectedAngularVelocity}")

                CenterLinearVelocity:vector3 = SphereAtCenter.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[CenterLinearVelocity, ExpectedLinearVelocity, AtPositionVelocityTolerance]) then return Fail("ApplyLinearImpulseAtPosition at the center of mass gave the velocity {CenterLinearVelocity}. Expected {ExpectedLinearVelocity}")
                CenterAngularVelocity:vector3 = SphereAtCenter.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[CenterAngularVelocity, ZeroVector, AtPositionVelocityTolerance]) then return Fail("ApplyLinearImpulseAtPosition at the center of mass gave the angular velocity {CenterAngularVelocity}. Expected {ZeroVector}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397166: ApplyForceAtPosition must have the same effect as ApplyForce plus the ApplyTorque that the force
        # causes about the center of mass. A force at the center of mass must not cause rotation. The test uses the
        # origin of the sphere entity as the center of mass of the sphere.
        @experimental
        Test_ApplyForceAtPosition<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                # The force has no Left component, so the spheres do not move toward each other
                SphereAtPosition := Init_DynamicSphereWithoutGravity(Sim)
                SphereReference := Init_DynamicSphereWithoutGravity(Sim, ?LeftOffset := 2.0 * DynamicSphereRowPitch)
                SphereAtCenter := Init_DynamicSphereWithoutGravity(Sim, ?LeftOffset := 4.0 * DynamicSphereRowPitch)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                Force:vector3 = vector3{Left:=0.0,Up:=1000.0,Forward:=300.0}
                # The position of the force relative to the center of mass, in centimeters
                Offset:vector3 = vector3{Left:=20.0,Up:=0.0,Forward:=40.0}
                # Run
                SphereAtPosition.Body.ApplyForceAtPosition(Force, SphereAtPosition.Entity.GetGlobalTransform().Translation + Offset)
                SphereReference.Body.ApplyForce(Force)
                # The torque is in N m, so the offset is converted to meters
                SphereReference.Body.ApplyTorque(CrossProduct(Offset / 100.0, Force))
                SphereAtCenter.Body.ApplyForceAtPosition(Force, SphereAtCenter.Entity.GetGlobalTransform().Translation)
                # The three spheres step together, so once the reference sphere turns, the others have their results too
                AwaitSpeed(SphereReference.Body, UE_KINDA_SMALL_NUMBER, ?Angular := true)

                ExpectedLinearVelocity:vector3 = SphereReference.Body.GetLinearVelocity()
                ExpectedAngularVelocity:vector3 = SphereReference.Body.GetAngularVelocity()
                if (ExpectedAngularVelocity.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyTorque didn't change the angular velocity of the reference sphere")

                LinearVelocity:vector3 = SphereAtPosition.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[LinearVelocity, ExpectedLinearVelocity, AtPositionVelocityTolerance]) then return Fail("ApplyForceAtPosition gave the velocity {LinearVelocity}. Expected {ExpectedLinearVelocity}")
                AngularVelocity:vector3 = SphereAtPosition.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[AngularVelocity, ExpectedAngularVelocity, AtPositionVelocityTolerance]) then return Fail("ApplyForceAtPosition gave the angular velocity {AngularVelocity}. Expected {ExpectedAngularVelocity}")

                CenterLinearVelocity:vector3 = SphereAtCenter.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[CenterLinearVelocity, ExpectedLinearVelocity, AtPositionVelocityTolerance]) then return Fail("ApplyForceAtPosition at the center of mass gave the velocity {CenterLinearVelocity}. Expected {ExpectedLinearVelocity}")
                CenterAngularVelocity:vector3 = SphereAtCenter.Body.GetAngularVelocity()
                if (not IsFiniteAndAlmostEqual[CenterAngularVelocity, ZeroVector, AtPositionVelocityTolerance]) then return Fail("ApplyForceAtPosition at the center of mass gave the angular velocity {CenterAngularVelocity}. Expected {ZeroVector}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397166: GetVelocityAtPosition must return the velocity of the point of the body that is at Position, and
        # NaN if Position is not finite. The test uses the origin of the sphere entity as the center of mass of the
        # sphere.
        @experimental
        Test_GetVelocityAtPosition<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                LinearVelocity:vector3 = vector3{Left:=1.0,Up:=2.0,Forward:=3.0}
                AngularVelocity:vector3 = vector3{Left:=0.5,Up:=-1.0,Forward:=1.5}
                # A position relative to the center of mass, in centimeters
                Offset:vector3 = vector3{Left:=20.0,Up:=-10.0,Forward:=40.0}
                # Run
                # All reads are in the same frame as the sets, so the solver does not change the values first
                SphereMesh.Body.SetLinearVelocity(LinearVelocity)
                SphereMesh.Body.SetAngularVelocity(AngularVelocity)
                Center:vector3 = SphereMesh.Entity.GetGlobalTransform().Translation

                CenterResult:vector3 = SphereMesh.Body.GetVelocityAtPosition(Center)
                if (not IsFiniteAndAlmostEqual[CenterResult, LinearVelocity, UE_KINDA_SMALL_NUMBER]) then return Fail("GetVelocityAtPosition at the center of mass returned {CenterResult}. Expected {LinearVelocity}")

                # The velocity is in meters per second, so the offset is converted to meters
                ExpectedOffsetResult:vector3 = LinearVelocity + CrossProduct(AngularVelocity, Offset / 100.0)
                OffsetResult:vector3 = SphereMesh.Body.GetVelocityAtPosition(Center + Offset)
                if (not IsFiniteAndAlmostEqual[OffsetResult, ExpectedOffsetResult, UE_KINDA_SMALL_NUMBER]) then return Fail("GetVelocityAtPosition away from the center of mass returned {OffsetResult}. Expected {ExpectedOffsetResult}")

                for (InvalidPosition : NonFiniteTestVectors):
                    Result:vector3 = SphereMesh.Body.GetVelocityAtPosition(InvalidPosition)
                    if (Result.Left.IsFinite[] or Result.Up.IsFinite[] or Result.Forward.IsFinite[]) then return Fail("GetVelocityAtPosition({InvalidPosition}) returned {Result}. Expected NaN in all components")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397166: ApplyLinearImpulseAtPosition must ignore a NaN or Inf impulse or position.
        # The sphere starts at rest each time, so any change in its motion shows that the impulse was applied.
        @experimental
        Test_ApplyLinearImpulseAtPosition_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                ValidImpulse:vector3 = vector3{Left:=0.0,Up:=100.0,Forward:=0.0}
                ValidPosition:vector3 = SphereMesh.Entity.GetGlobalTransform().Translation + vector3{Left:=0.0,Up:=0.0,Forward:=40.0}
                # Run
                # A valid impulse must change the velocity. Otherwise the checks below cannot detect an applied impulse.
                SphereMesh.Body.ApplyLinearImpulseAtPosition(ValidImpulse, ValidPosition)
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER)
                ValidResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (ValidResult.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyLinearImpulseAtPosition with a valid impulse didn't change the velocity")

                for (InvalidVector : NonFiniteTestVectors):
                    SphereMesh.Body.SetLinearVelocity(ZeroVector)
                    SphereMesh.Body.SetAngularVelocity(ZeroVector)
                    SphereMesh.Body.ApplyLinearImpulseAtPosition(InvalidVector, ValidPosition)
                    Sleep(NonFiniteApplyWaitSeconds)
                    InvalidImpulseLinearResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                    InvalidImpulseAngularResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                    if (not (IsFiniteAndAlmostEqual[InvalidImpulseLinearResult, ZeroVector, UE_KINDA_SMALL_NUMBER] and IsFiniteAndAlmostEqual[InvalidImpulseAngularResult, ZeroVector, UE_KINDA_SMALL_NUMBER])) then return Fail("ApplyLinearImpulseAtPosition({InvalidVector}, {ValidPosition}) changed the motion. Velocity {InvalidImpulseLinearResult}, angular velocity {InvalidImpulseAngularResult}")

                    SphereMesh.Body.SetLinearVelocity(ZeroVector)
                    SphereMesh.Body.SetAngularVelocity(ZeroVector)
                    SphereMesh.Body.ApplyLinearImpulseAtPosition(ValidImpulse, InvalidVector)
                    Sleep(NonFiniteApplyWaitSeconds)
                    InvalidPositionLinearResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                    InvalidPositionAngularResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                    if (not (IsFiniteAndAlmostEqual[InvalidPositionLinearResult, ZeroVector, UE_KINDA_SMALL_NUMBER] and IsFiniteAndAlmostEqual[InvalidPositionAngularResult, ZeroVector, UE_KINDA_SMALL_NUMBER])) then return Fail("ApplyLinearImpulseAtPosition({ValidImpulse}, {InvalidVector}) changed the motion. Velocity {InvalidPositionLinearResult}, angular velocity {InvalidPositionAngularResult}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-397166: ApplyForceAtPosition must ignore a NaN or Inf force or position.
        # The sphere starts at rest each time, so any change in its motion shows that the force was applied.
        @experimental
        Test_ApplyForceAtPosition_NonFinite<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ZeroVector:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0}
                ValidForce:vector3 = vector3{Left:=0.0,Up:=10000.0,Forward:=0.0}
                ValidPosition:vector3 = SphereMesh.Entity.GetGlobalTransform().Translation + vector3{Left:=0.0,Up:=0.0,Forward:=40.0}
                # Run
                # A valid force must change the velocity. Otherwise the checks below cannot detect an applied force.
                SphereMesh.Body.ApplyForceAtPosition(ValidForce, ValidPosition)
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER)
                ValidResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (ValidResult.IsAlmostZero[UE_KINDA_SMALL_NUMBER]) then return Fail("ApplyForceAtPosition with a valid force didn't change the velocity")

                for (InvalidVector : NonFiniteTestVectors):
                    SphereMesh.Body.SetLinearVelocity(ZeroVector)
                    SphereMesh.Body.SetAngularVelocity(ZeroVector)
                    SphereMesh.Body.ApplyForceAtPosition(InvalidVector, ValidPosition)
                    Sleep(NonFiniteApplyWaitSeconds)
                    InvalidForceLinearResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                    InvalidForceAngularResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                    if (not (IsFiniteAndAlmostEqual[InvalidForceLinearResult, ZeroVector, UE_KINDA_SMALL_NUMBER] and IsFiniteAndAlmostEqual[InvalidForceAngularResult, ZeroVector, UE_KINDA_SMALL_NUMBER])) then return Fail("ApplyForceAtPosition({InvalidVector}, {ValidPosition}) changed the motion. Velocity {InvalidForceLinearResult}, angular velocity {InvalidForceAngularResult}")

                    SphereMesh.Body.SetLinearVelocity(ZeroVector)
                    SphereMesh.Body.SetAngularVelocity(ZeroVector)
                    SphereMesh.Body.ApplyForceAtPosition(ValidForce, InvalidVector)
                    Sleep(NonFiniteApplyWaitSeconds)
                    InvalidPositionLinearResult:vector3 = SphereMesh.Body.GetLinearVelocity()
                    InvalidPositionAngularResult:vector3 = SphereMesh.Body.GetAngularVelocity()
                    if (not (IsFiniteAndAlmostEqual[InvalidPositionLinearResult, ZeroVector, UE_KINDA_SMALL_NUMBER] and IsFiniteAndAlmostEqual[InvalidPositionAngularResult, ZeroVector, UE_KINDA_SMALL_NUMBER])) then return Fail("ApplyForceAtPosition({ValidForce}, {InvalidVector}) changed the motion. Velocity {InvalidPositionLinearResult}, angular velocity {InvalidPositionAngularResult}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-400981: SetMaxLinearVelocity must limit the linear speed of the body. 0.0 must stop linear motion, and Inf
        # must remove the limit. By default there is no limit.
        @experimental
        Test_MaxLinearVelocity<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                Limit:float = 2.0
                FastVelocity:vector3 = vector3{Left:=0.0,Up:=10.0,Forward:=0.0}
                FastSpeed:float = FastVelocity.Length()
                # Run
                DefaultLimit:float = SphereMesh.Body.GetMaxLinearVelocity()
                if (DefaultLimit <> Inf) then return Fail("GetMaxLinearVelocity returned {DefaultLimit} by default. Expected Inf")

                SphereMesh.Body.SetMaxLinearVelocity(Limit)
                LimitResult:float = SphereMesh.Body.GetMaxLinearVelocity()
                if (not (LimitResult.IsFinite[] and Abs(LimitResult - Limit) <= UE_KINDA_SMALL_NUMBER)) then return Fail("GetMaxLinearVelocity returned {LimitResult} after SetMaxLinearVelocity({Limit})")
                # The simulation reduces the speed on the next step. Linear damping can then make it slightly smaller.
                SphereMesh.Body.SetLinearVelocity(FastVelocity)
                AwaitSpeed(SphereMesh.Body, Limit + MaxVelocityTolerance, ?Above := false)
                LimitedSpeed:float = SphereMesh.Body.GetLinearVelocity().Length()
                if (not (LimitedSpeed <= Limit + MaxVelocityTolerance and LimitedSpeed >= 0.9 * Limit)) then return Fail("With a limit of {Limit}, the speed was {LimitedSpeed}")

                SphereMesh.Body.SetMaxLinearVelocity(0.0)
                SphereMesh.Body.SetLinearVelocity(FastVelocity)
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER, ?Above := false)
                StoppedSpeed:float = SphereMesh.Body.GetLinearVelocity().Length()
                if (StoppedSpeed > UE_KINDA_SMALL_NUMBER) then return Fail("With a limit of 0.0, the speed was {StoppedSpeed}")

                SphereMesh.Body.SetMaxLinearVelocity(Inf)
                NoLimitResult:float = SphereMesh.Body.GetMaxLinearVelocity()
                if (NoLimitResult <> Inf) then return Fail("GetMaxLinearVelocity returned {NoLimitResult} after SetMaxLinearVelocity(Inf). Expected Inf")

                SphereMesh.Body.SetLinearVelocity(FastVelocity)
                Sleep(NonFiniteApplyWaitSeconds)
                UnlimitedSpeed:float = SphereMesh.Body.GetLinearVelocity().Length()
                if (UnlimitedSpeed < 0.9 * FastSpeed) then return Fail("With no limit, the speed was {UnlimitedSpeed}. Expected about {FastSpeed}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-400981: SetMaxAngularVelocity must limit the angular speed of the body. 0.0 must stop rotation, and Inf
        # must remove the limit. By default the limit is the finite value in the physics settings of the project.
        @experimental
        Test_MaxAngularVelocityLimit<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                Limit:float = 1.0
                FastAngularVelocity:vector3 = vector3{Left:=0.0,Up:=5.0,Forward:=0.0}
                FastAngularSpeed:float = FastAngularVelocity.Length()
                # Run
                DefaultLimit:float = SphereMesh.Body.GetMaxAngularVelocity()
                if (not (DefaultLimit.IsFinite[] and DefaultLimit > 0.0)) then return Fail("GetMaxAngularVelocity returned {DefaultLimit} by default. Expected a finite value greater than zero")

                SphereMesh.Body.SetMaxAngularVelocity(Limit)
                LimitResult:float = SphereMesh.Body.GetMaxAngularVelocity()
                if (not (LimitResult.IsFinite[] and Abs(LimitResult - Limit) <= UE_KINDA_SMALL_NUMBER)) then return Fail("GetMaxAngularVelocity returned {LimitResult} after SetMaxAngularVelocity({Limit})")
                # The simulation reduces the angular speed on the next step
                SphereMesh.Body.SetAngularVelocity(FastAngularVelocity)
                AwaitSpeed(SphereMesh.Body, Limit + MaxVelocityTolerance, ?Above := false, ?Angular := true)
                LimitedSpeed:float = SphereMesh.Body.GetAngularVelocity().Length()
                if (not (LimitedSpeed <= Limit + MaxVelocityTolerance and LimitedSpeed >= 0.9 * Limit)) then return Fail("With a limit of {Limit}, the angular speed was {LimitedSpeed}")

                SphereMesh.Body.SetMaxAngularVelocity(0.0)
                SphereMesh.Body.SetAngularVelocity(FastAngularVelocity)
                AwaitSpeed(SphereMesh.Body, UE_KINDA_SMALL_NUMBER, ?Above := false, ?Angular := true)
                StoppedSpeed:float = SphereMesh.Body.GetAngularVelocity().Length()
                if (StoppedSpeed > UE_KINDA_SMALL_NUMBER) then return Fail("With a limit of 0.0, the angular speed was {StoppedSpeed}")

                SphereMesh.Body.SetMaxAngularVelocity(Inf)
                NoLimitResult:float = SphereMesh.Body.GetMaxAngularVelocity()
                if (NoLimitResult <> Inf) then return Fail("GetMaxAngularVelocity returned {NoLimitResult} after SetMaxAngularVelocity(Inf). Expected Inf")

                SphereMesh.Body.SetAngularVelocity(FastAngularVelocity)
                Sleep(NonFiniteApplyWaitSeconds)
                UnlimitedSpeed:float = SphereMesh.Body.GetAngularVelocity().Length()
                if (UnlimitedSpeed < 0.9 * FastAngularSpeed) then return Fail("With no limit, the angular speed was {UnlimitedSpeed}. Expected about {FastAngularSpeed}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-400981: SetMaxLinearVelocity and SetMaxAngularVelocity must reject NaN or a negative value and keep the
        # last valid limit.
        @experimental
        Test_MaxVelocity_Rejected<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                ValidLinearLimit:float = 3.0
                ValidAngularLimit:float = 4.0
                # Run
                SphereMesh.Body.SetMaxLinearVelocity(ValidLinearLimit)
                SphereMesh.Body.SetMaxAngularVelocity(ValidAngularLimit)
                for (Invalid : array{-1.0, -Inf, NaN}):
                    SphereMesh.Body.SetMaxLinearVelocity(Invalid)
                    LinearResult:float = SphereMesh.Body.GetMaxLinearVelocity()
                    if (not (LinearResult.IsFinite[] and Abs(LinearResult - ValidLinearLimit) <= UE_KINDA_SMALL_NUMBER)) then return Fail("SetMaxLinearVelocity({Invalid}) changed the limit. Expected {ValidLinearLimit}, got {LinearResult}")

                    SphereMesh.Body.SetMaxAngularVelocity(Invalid)
                    AngularResult:float = SphereMesh.Body.GetMaxAngularVelocity()
                    if (not (AngularResult.IsFinite[] and Abs(AngularResult - ValidAngularLimit) <= UE_KINDA_SMALL_NUMBER)) then return Fail("SetMaxAngularVelocity({Invalid}) changed the limit. Expected {ValidAngularLimit}, got {AngularResult}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-400981: GetCenterOfMassPosition must return the center of mass in world space, in centimeters. The test uses
        # the origin of the sphere entity as the center of mass of the sphere.
        @experimental
        Test_GetCenterOfMassPosition<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_DynamicSphereWithoutGravity(Sim)
                # Run
                # Tolerance in centimeters
                PositionTolerance:float = 0.01
                Expected:vector3 = SphereMesh.Entity.GetGlobalTransform().Translation
                Result:vector3 = SphereMesh.Body.GetCenterOfMassPosition()
                if (not IsFiniteAndAlmostEqual[Result, Expected, PositionTolerance]) then return Fail("GetCenterOfMassPosition returned {Result}. Expected {Expected}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-393168: spawns a sphere with gravity, sets Collidable and Queryable on its mesh_component before or after
        # SetDynamic(true), and checks that the sphere is dynamic and falls. A dynamic body must simulate even if it
        # collides with nothing. The sphere starts high enough that it cannot reach the ground in the test time.
        @experimental
        CheckSetDynamicWithCollisionFlags<epic_internal>(Collidable:logic, Queryable:logic, SetFlagsFirst:logic)<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_Sphere(Sim, vector3{Left:=0.0,Up:=DynamicSphereDropUp,Forward:=0.0} + LocationOffset)
                # Run
                if (SetFlagsFirst?):
                    set SphereMesh.Collidable = Collidable
                    set SphereMesh.Queryable = Queryable
                SphereMesh.Body.SetDynamic(true)
                if (not SetFlagsFirst?):
                    set SphereMesh.Collidable = Collidable
                    set SphereMesh.Queryable = Queryable
                if (not SphereMesh.Body.GetDynamic()?) then return Fail("GetDynamic returned false after SetDynamic(true)")

                StartUp:float = SphereMesh.Entity.GetGlobalTransform().Translation.Up
                AwaitUp(SphereMesh.Entity, StartUp - SetDynamicMinFallDistance, ?Above := false)
                EndUp:float = SphereMesh.Entity.GetGlobalTransform().Translation.Up
                # The velocity and mass are in the failure message, to help find the cause
                Velocity:vector3 = SphereMesh.Body.GetLinearVelocity()
                Mass:float = SphereMesh.Body.GetMass()
                if (StartUp - EndUp < SetDynamicMinFallDistance) then return Fail("The sphere did not fall. Up changed from {StartUp} to {EndUp}. Velocity {Velocity}, mass {Mass}")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-393168: SetDynamic with Collidable=true and Queryable=true, set before SetDynamic
        @experimental
        Test_SetDynamic_CollidableAndQueryable<epic_internal>()<suspends>:test_physics_result =
            return CheckSetDynamicWithCollisionFlags(true, true, true)

        # UE-393168: SetDynamic with Collidable=true and Queryable=false, set before SetDynamic
        @experimental
        Test_SetDynamic_CollidableOnly<epic_internal>()<suspends>:test_physics_result =
            return CheckSetDynamicWithCollisionFlags(true, false, true)

        # UE-393168: SetDynamic with Collidable=false and Queryable=true, set before SetDynamic
        @experimental
        Test_SetDynamic_QueryableOnly<epic_internal>()<suspends>:test_physics_result =
            return CheckSetDynamicWithCollisionFlags(false, true, true)

        # UE-393168: SetDynamic with Collidable=false and Queryable=false, set before SetDynamic
        @experimental
        Test_SetDynamic_NoCollision<epic_internal>()<suspends>:test_physics_result =
            return CheckSetDynamicWithCollisionFlags(false, false, true)

        # UE-393168: SetDynamic with Collidable=false and Queryable=true, set after SetDynamic
        @experimental
        Test_SetDynamic_QueryableOnly_FlagsAfter<epic_internal>()<suspends>:test_physics_result =
            return CheckSetDynamicWithCollisionFlags(false, true, false)

        # UE-393168: SetDynamic with Collidable=false and Queryable=false, set after SetDynamic
        @experimental
        Test_SetDynamic_NoCollision_FlagsAfter<epic_internal>()<suspends>:test_physics_result =
            return CheckSetDynamicWithCollisionFlags(false, false, false)

        # UE-393168: a sphere created with the given Collidable and Queryable must have the same mass as a sphere with
        # collision, and the same impulse must give it the same change in velocity. The shapes define the mass, whatever
        # their collision settings.
        @experimental
        CheckMassWithCollisionFlags<epic_internal>(Collidable:logic, Queryable:logic)<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                ReferenceSphere := Init_DynamicSphereWithoutGravity(Sim)
                TestSphere := Init_SphereWithCollisionFlags(Sim, vector3{Left:=2.0 * DynamicSphereRowPitch,Up:=150.0,Forward:=0.0} + LocationOffset, Collidable, Queryable)
                TestSphere.Body.SetDynamic(true)
                TestSphere.Body.SetGravityEnabled(false)
                Impulse:vector3 = vector3{Left:=0.0,Up:=100.0,Forward:=0.0}
                # Run
                ReferenceMass:float = ReferenceSphere.Body.GetMass()
                TestMass:float = TestSphere.Body.GetMass()
                if (not (ReferenceMass.IsFinite[] and ReferenceMass > 0.0)) then return Fail("The reference sphere has mass {ReferenceMass}")
                if (not (TestMass.IsFinite[] and Abs(TestMass - ReferenceMass) <= MassRelativeTolerance * ReferenceMass)) then return Fail("The mass is {TestMass}. Expected {ReferenceMass}, the mass of the same sphere with collision")

                ReferenceSphere.Body.ApplyLinearImpulse(Impulse)
                TestSphere.Body.ApplyLinearImpulse(Impulse)
                # Both spheres step together, so once the reference sphere moves, the test sphere has its result too
                AwaitSpeed(ReferenceSphere.Body, UE_KINDA_SMALL_NUMBER)
                ReferenceVelocity:vector3 = ReferenceSphere.Body.GetLinearVelocity()
                TestVelocity:vector3 = TestSphere.Body.GetLinearVelocity()
                if (not IsFiniteAndAlmostEqual[TestVelocity, ReferenceVelocity, AtPositionVelocityTolerance]) then return Fail("An impulse gave the velocity {TestVelocity}. Expected {ReferenceVelocity}, the velocity of the same sphere with collision")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-393168: the mass of a sphere created with Collidable=true and Queryable=false
        @experimental
        Test_Mass_CollidableOnly<epic_internal>()<suspends>:test_physics_result =
            return CheckMassWithCollisionFlags(true, false)

        # UE-393168: the mass of a sphere created with Collidable=false and Queryable=true
        @experimental
        Test_Mass_QueryableOnly<epic_internal>()<suspends>:test_physics_result =
            return CheckMassWithCollisionFlags(false, true)

        # UE-393168: the mass of a sphere created with Collidable=false and Queryable=false
        @experimental
        Test_Mass_NoCollision<epic_internal>()<suspends>:test_physics_result =
            return CheckMassWithCollisionFlags(false, false)

        # UE-393168: a mesh part without collision that has never been dynamic has no physics body, so GetMass and
        # GetLinearVelocity return NaN. SetDynamic(true) creates the physics body, and SetDynamic(false) keeps it.
        # This tests the current behavior. A future version may return the mass before the mesh part is physical, and
        # this test must then change.
        @experimental
        Test_NoPhysicsBody_UntilDynamic<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_SphereWithCollisionFlags(Sim, vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset, false, false)
                # Run
                NoBodyMass:float = SphereMesh.Body.GetMass()
                if (NoBodyMass.IsFinite[]) then return Fail("GetMass returned {NoBodyMass} before the mesh part was physical. Expected NaN")
                NoBodyVelocity:vector3 = SphereMesh.Body.GetLinearVelocity()
                if (NoBodyVelocity.Left.IsFinite[] or NoBodyVelocity.Up.IsFinite[] or NoBodyVelocity.Forward.IsFinite[]) then return Fail("GetLinearVelocity returned {NoBodyVelocity} before the mesh part was physical. Expected NaN in all components")
                if (SphereMesh.Body.GetDynamic()?) then return Fail("GetDynamic returned true before SetDynamic(true)")

                SphereMesh.Body.SetDynamic(true)
                SphereMesh.Body.SetGravityEnabled(false)
                DynamicMass:float = SphereMesh.Body.GetMass()
                if (not (DynamicMass.IsFinite[] and DynamicMass > 0.0)) then return Fail("GetMass returned {DynamicMass} after SetDynamic(true). Expected a finite value greater than zero")

                # The physics body is kept when the mesh part stops being dynamic
                SphereMesh.Body.SetDynamic(false)
                KinematicMass:float = SphereMesh.Body.GetMass()
                if (not (KinematicMass.IsFinite[] and Abs(KinematicMass - DynamicMass) <= MassRelativeTolerance * DynamicMass)) then return Fail("GetMass returned {KinematicMass} after SetDynamic(false). Expected {DynamicMass}, because the physics body is kept")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-393168: a mesh part without collision has no physics body until collision is turned on. The physics body
        # is then kept when collision is turned off again. This tests the current behavior. A future version may return
        # the mass before the mesh part is physical, and this test must then change.
        @experimental
        Test_NoPhysicsBody_UntilCollidable<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_SphereWithCollisionFlags(Sim, vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset, false, false)
                # Run
                NoBodyMass:float = SphereMesh.Body.GetMass()
                if (NoBodyMass.IsFinite[]) then return Fail("GetMass returned {NoBodyMass} before collision was turned on. Expected NaN")

                set SphereMesh.Collidable = true
                CollidableMass:float = SphereMesh.Body.GetMass()
                if (not (CollidableMass.IsFinite[] and CollidableMass > 0.0)) then return Fail("GetMass returned {CollidableMass} after collision was turned on. Expected a finite value greater than zero")

                # The physics body is kept when collision is turned off again
                set SphereMesh.Collidable = false
                NoCollisionMass:float = SphereMesh.Body.GetMass()
                if (not (NoCollisionMass.IsFinite[] and Abs(NoCollisionMass - CollidableMass) <= MassRelativeTolerance * CollidableMass)) then return Fail("GetMass returned {NoCollisionMass} after collision was turned off. Expected {CollidableMass}, because the physics body is kept")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-393176
        # IMPORTANT NOTES for Test_SetDynamicDoesntDropTransform_Instantiation/Test_SetDynamicDoesntDropTransform_Teleportation in relation to future CI development: 
        # 1) It is important that the world origin (0,0,0) is not occupied 
        # 2) These tests must ignore LocationOffset. Currently, Horde does not run Verse physics tests parallelized. 
        #    However, if Verse physics tests are run paralellized in future, each test should either be run when no other Verse physics tests are running, 
        #    or guarantee that each is the sole test running near (0,0,0)
        # Both of these conditions are met in the current Horde setup running VersePrototypes. If the Horde setup were to change, please make sure these conditions are still met. 
        @experimental
        Test_SetDynamicDoesntDropTransform_Instantiation<epic_internal>()<suspends>:test_physics_result = # Does a same-frame SetDynamic stomp the transform given in entities upon initialization?
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                InstantiationPosition:vector3 := vector3{Left:=200.0}
                # Not using Init_* functions because this function tests an edgecase in instantiation/physics timing 
                # It should be resistant to changes made for initialization of other, less timing critical, tests
                E:entity = entity{}
                E.SetLocalTransform(transform{Translation:=InstantiationPosition})
                Mesh:test_physics_sphere_mesh_component = test_physics_sphere_mesh_component{Entity := E}
                E.AddComponents(array{Mesh})
                Sim.AddEntities(array{E})
                set TestEntities += array{E}
                # Run
                Mesh.Body.SetDynamic(true) # Same-frame SetDynamic; Ran immediately after instantiating the entity at a given transform
                Pos := E.GetGlobalTransform().Translation
                # We intentionally ignore LocationOffset here. In the fail case for this test, 
                # physics will stomp the transform with a default initialization at the origin of the world (0,0,0)
                DistToOrigin:float := Distance(Pos, vector3{}) 
                DistToTarget:float := Distance(Pos, InstantiationPosition)
                if(DistToOrigin < DistToTarget):
                    return Fail("SetDynamic wiped out the transform given during the entity's instantiation. Physics stomped this value with a default 0,0,0 translation")
                return Succeed(?AdditionalInfo := "DistToOrigin: {DistToOrigin}, DistToTarget: {DistToTarget}")
            return Fail("Failed to find simulation entity")
        @experimental
        Test_SetDynamicDoesntDropTransform_Teleportation<epic_internal>()<suspends>:test_physics_result = # Does a same-frame SetDynamic stomp the transform update applied during teleportation?
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                InitialPosition:vector3 := vector3{Left:=200.0} + LocationOffset
                TeleportPosition:vector3 := vector3{Left:=400.0} + LocationOffset
                Mesh := Init_Sphere(Sim, InitialPosition) 
                # Run
                # Give physics time to receive the initial transform update after instantiation (Test_SetDynamicDoesntDropTransform_Instantiation tests where this is not done)
                Sleep(1.0) 
                # Teleport, then same-frame SetDynamic
                Mesh.Entity.SetGlobalTransform(transform{Translation:=TeleportPosition}) 
                Mesh.Body.SetDynamic(true)
                Pos := Mesh.Entity.GetGlobalTransform().Translation
                DistToOrigin:float := Distance(Pos, vector3{}) 
                DistToInitialPosition:float := Distance(Pos, InitialPosition)
                DistToTeleportedPosition:float := Distance(Pos, TeleportPosition)
                if(DistToOrigin < DistToInitialPosition and DistToOrigin < DistToTeleportedPosition):
                    return Fail("SetDynamic wiped out the transform update applied during teleportation. Physics stomped this value with a default 0,0,0 translation. This means physics didn't get InitialPosition on initialization")
                if(DistToInitialPosition < DistToTeleportedPosition):
                    return Fail("SetDynamic wiped out the transform update applied during teleportation. Physics stomped this value with the prior translation (where it was before teleportation)")
                return Succeed(?AdditionalInfo := "DistToOrigin: {DistToOrigin}, DistToInitialPosition: {DistToInitialPosition}, DistToTeleportedPosition: {DistToTeleportedPosition}")
            return Fail("Failed to find simulation entity")

        # A has_ue_physics_properties setter called before the mesh_part is initialized must keep its value: the impl stores
        # it and has_ue_physics_properties_impl::OnInitializedInternal applies it. Sets gravity off before the entity enters
        # the simulation, then reads it back once the part is simulating.
        # Note: Not in physics_test, so only the C++ spec in SceneGraphPhysicsTests.cpp runs it.
        @experimental
        Test_SetGravityEnabledBeforeInit<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init: not Init_Sphere, which adds the entity to the simulation before returning
                SphereEntity:entity = entity{}
                SphereEntity.SetLocalTransform(transform{Translation := vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset})
                SphereMesh:test_physics_sphere_mesh_component = test_physics_sphere_mesh_component{Entity := SphereEntity}
                SphereMesh.Body.SetGravityEnabled(false)
                SphereEntity.AddComponents(array{SphereMesh})
                Sim.AddEntities(array{SphereEntity})
                set TestEntities += array{SphereEntity}
                # Run: wait for the part's body. Without one, gravity also reads as off.
                var Waited:float = 0.0
                loop:
                    Mass:float = SphereMesh.Body.GetMass()
                    if (Mass.IsFinite[] and Mass > 0.0) then break
                    if (Waited >= PhysicsResultTimeoutSeconds) then return Fail("The sphere has no physics body after {Waited} seconds")
                    Sleep(0.1)
                    set Waited += 0.1
                GravityEnabled:logic = SphereMesh.Body.GetGravityEnabled()
                if (GravityEnabled = true) then return Fail("SetGravityEnabled(false) called before the mesh_part was initialized was lost")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # Same-frame move visibility: a SetGlobalTransform must be visible to a physics query issued
        # in the same frame, both when it moves a body into the query and when it moves it back out.
        # The move-out check is the one a stale body pose fails.
        # ----------------------------------------------------------------------

        @experimental
        Test_SameFrameMoveVisibleToOverlapQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The Sphere asset has a 50 unit radius: centers 60 apart overlap, 500 apart do not
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OverlapPos:vector3 = QueryPos + vector3{Left:=60.0}
                AwayPos:vector3 = QueryPos + vector3{Left:=500.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                MovingMesh := Init_Sphere(Sim, AwayPos)
                QueryMesh.Body.SetGravityEnabled(false)
                MovingMesh.Body.SetGravityEnabled(false)
                # Let the bodies register; node placement drains only at the start of a frame
                Sleep(0.0)
                var MovingHits:[]overlap_hit = array{}
                set MovingHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = MovingMesh) {Hit}
                if (MovingHits.Length > 0) then return Fail("Setup: the moving sphere overlaps the query sphere before being moved onto it")
                # Move in, query in the same frame
                MovingMesh.Entity.SetGlobalTransform(transform{Translation:=OverlapPos})
                set MovingHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = MovingMesh) {Hit}
                if (MovingHits.Length = 0) then return Fail("A sphere moved onto the query sphere is not overlapped in the same frame")
                # Move out, query in the same frame: a stale body pose still reports the overlap
                MovingMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                set MovingHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = MovingMesh) {Hit}
                if (MovingHits.Length > 0) then return Fail("A sphere moved away from the query sphere is still overlapped in the same frame")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_SameFrameMoveVisibleToSweepQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The sweep travels 400 up from the query sphere; a sphere 300 up sits on the path, one 500 left does not
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OnPathPos:vector3 = QueryPos + vector3{Up:=300.0}
                AwayPos:vector3 = QueryPos + vector3{Left:=500.0}
                SweepDelta:vector3 = vector3{Up:=400.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                MovingMesh := Init_Sphere(Sim, AwayPos)
                QueryMesh.Body.SetGravityEnabled(false)
                MovingMesh.Body.SetGravityEnabled(false)
                # Let the bodies register; node placement drains only at the start of a frame
                Sleep(0.0)
                var MovingHits:[]sweep_hit = array{}
                set MovingHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = MovingMesh) {Hit}
                if (MovingHits.Length > 0) then return Fail("Setup: the moving sphere is on the sweep path before being moved onto it")
                # Move onto the path, sweep in the same frame
                MovingMesh.Entity.SetGlobalTransform(transform{Translation:=OnPathPos})
                set MovingHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = MovingMesh) {Hit}
                if (MovingHits.Length = 0) then return Fail("A sphere moved onto the sweep path is not hit in the same frame")
                # Move off the path, sweep in the same frame: a stale body pose is still hit
                MovingMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                set MovingHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = MovingMesh) {Hit}
                if (MovingHits.Length > 0) then return Fail("A sphere moved off the sweep path is still hit in the same frame")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # UE-398248: same-frame query visibility of added and removed entities
        # The spawn and removal twins of the Test_SameFrameMove* testcases above. Those place both spheres a frame
        # ahead because a mesh added mid-frame registers its transform push node for placement at the next frame
        # start, so a same-frame move of a just-added entity is not pushed ahead of a query. Nothing here sleeps
        # between an add or a removal and the query that has to see it.
        # ----------------------------------------------------------------------

        @experimental
        Test_SameFrameAddVisibleToOverlapQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The Sphere asset has a 50 unit radius: centers 60 apart overlap, 500 apart do not
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OverlapPos:vector3 = QueryPos + vector3{Left:=60.0}
                AwayPos:vector3 = QueryPos + vector3{Left:=500.0}
                OtherAwayPos:vector3 = QueryPos + vector3{Left:=-500.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                QueryMesh.Body.SetGravityEnabled(false)
                # Only the query sphere gets a frame to place; every sphere below is queried in the frame that added it
                Sleep(0.0)
                # Add onto the query sphere, query in the same frame
                AddedMesh := Init_Sphere(Sim, OverlapPos)
                AddedMesh.Body.SetGravityEnabled(false)
                var AddedHits:[]overlap_hit = array{}
                set AddedHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = AddedMesh) {Hit}
                if (AddedHits.Length = 0) then return Fail("A sphere added onto the query sphere is not overlapped in the frame it was added")
                # Move away, query in the same frame: a push node that is not placed yet leaves the body at its spawn pose
                AddedMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                set AddedHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = AddedMesh) {Hit}
                if (AddedHits.Length > 0) then return Fail("A sphere added and moved away in the same frame is still overlapped at its spawn pose")
                # The other direction: add away, move onto the query sphere, query in the same frame
                MovedInMesh := Init_Sphere(Sim, OtherAwayPos)
                MovedInMesh.Body.SetGravityEnabled(false)
                MovedInMesh.Entity.SetGlobalTransform(transform{Translation:=OverlapPos})
                var MovedInHits:[]overlap_hit = array{}
                set MovedInHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = MovedInMesh) {Hit}
                if (MovedInHits.Length = 0) then return Fail("A sphere added away and moved onto the query sphere in the same frame is not overlapped")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_SameFrameAddVisibleToSweepQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The sweep travels 400 up from the query sphere; a sphere 300 up sits on the path, one 500 left does not
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OnPathPos:vector3 = QueryPos + vector3{Up:=300.0}
                AwayPos:vector3 = QueryPos + vector3{Left:=500.0}
                OtherAwayPos:vector3 = QueryPos + vector3{Left:=-500.0}
                SweepDelta:vector3 = vector3{Up:=400.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                QueryMesh.Body.SetGravityEnabled(false)
                # Only the query sphere gets a frame to place; every sphere below is swept in the frame that added it
                Sleep(0.0)
                # Add onto the path, sweep in the same frame
                AddedMesh := Init_Sphere(Sim, OnPathPos)
                AddedMesh.Body.SetGravityEnabled(false)
                var AddedHits:[]sweep_hit = array{}
                set AddedHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = AddedMesh) {Hit}
                if (AddedHits.Length = 0) then return Fail("A sphere added onto the sweep path is not hit in the frame it was added")
                # Move off the path, sweep in the same frame: a push node that is not placed yet leaves the body at its spawn pose
                AddedMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                set AddedHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = AddedMesh) {Hit}
                if (AddedHits.Length > 0) then return Fail("A sphere added and moved off the sweep path in the same frame is still hit at its spawn pose")
                # The other direction: add away, move onto the path, sweep in the same frame
                MovedInMesh := Init_Sphere(Sim, OtherAwayPos)
                MovedInMesh.Body.SetGravityEnabled(false)
                MovedInMesh.Entity.SetGlobalTransform(transform{Translation:=OnPathPos})
                var MovedInHits:[]sweep_hit = array{}
                set MovedInHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = MovedInMesh) {Hit}
                if (MovedInHits.Length = 0) then return Fail("A sphere added away and moved onto the sweep path in the same frame is not hit")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The spawn-then-teleport shape of a prefab: the sphere sits on a child entity and the parent is the one moved,
        # so the child's pose has to follow a parent moved in the frame that added them both.
        @experimental
        Test_SameFrameAddedChildVisibleToOverlapQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The Sphere asset has a 50 unit radius: centers 60 apart overlap, 500 apart do not
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OverlapPos:vector3 = QueryPos + vector3{Left:=60.0}
                AwayPos:vector3 = QueryPos + vector3{Left:=500.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                QueryMesh.Body.SetGravityEnabled(false)
                # Only the query sphere gets a frame to place
                Sleep(0.0)
                # A parent without a mesh, carrying the sphere on a child at its own origin, added away from the query sphere
                ParentEntity:entity = entity{}
                ParentEntity.SetLocalTransform(transform{Translation:=AwayPos})
                ChildEntity:entity = entity{}
                ChildMesh:test_physics_sphere_mesh_component = test_physics_sphere_mesh_component{Entity := ChildEntity}
                ChildEntity.AddComponents(array{ChildMesh})
                ParentEntity.AddEntities(array{ChildEntity})
                Sim.AddEntities(array{ParentEntity})
                set TestEntities += array{ParentEntity}
                ChildMesh.Body.SetGravityEnabled(false)
                var ChildHits:[]overlap_hit = array{}
                set ChildHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = ChildMesh) {Hit}
                if (ChildHits.Length > 0) then return Fail("Setup: the child sphere is overlapped at its spawn pose, away from the query sphere")
                # Move the parent onto the query sphere, query in the same frame
                ParentEntity.SetGlobalTransform(transform{Translation:=OverlapPos})
                set ChildHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = ChildMesh) {Hit}
                if (ChildHits.Length = 0) then return Fail("A child sphere whose parent was added and moved onto the query sphere in the same frame is not overlapped")
                # Move the parent away again, query in the same frame
                ParentEntity.SetGlobalTransform(transform{Translation:=AwayPos})
                set ChildHits = for (Hit : QueryMesh.Entity.FindOverlapHits(), Hit.TargetComponent = ChildMesh) {Hit}
                if (ChildHits.Length > 0) then return Fail("A child sphere whose parent was moved away in the same frame is still overlapped")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Three removals: a placed sphere, a sphere added in the same frame, and a placed dynamic sphere. Simulated
        # bodies are the ones with evidence of lingering, since Test_FindSweepHits_DynamicMeshParts has to wait for a
        # removed dynamic cube to drop out of its sweep.
        # The query source is a non-collidable volume (the Test_FindOverlapHits_DynamicMeshPart_* shape) rather than
        # a sphere, so the dynamic sphere is not pushed out of it before it is removed.
        @experimental
        Test_SameFrameRemoveVisibleToOverlapQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # A 300 unit cube around VolumePos; a 100 unit sphere at its center is well inside it
                VolumePos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                Volume := Init_Ground(Sim, ?Translation:=VolumePos, ?Scale:=vector3{Left:=3.0, Up:=3.0, Forward:=3.0})
                Volume.Body.SetCollidable(false)
                # A placed sphere: its body has been in the scene for a frame when it is removed
                PlacedMesh := Init_Sphere(Sim, VolumePos)
                PlacedMesh.Body.SetGravityEnabled(false)
                PlacedMesh.Body.SetCollidable(true)
                Sleep(0.0)
                var PlacedHits:[]overlap_hit = array{}
                set PlacedHits = for (Hit : Volume.Entity.FindOverlapHits(), Hit.TargetComponent = PlacedMesh) {Hit}
                if (PlacedHits.Length = 0) then return Fail("Setup: the placed sphere is not overlapped before being removed")
                PlacedMesh.Entity.RemoveFromParent()
                set PlacedHits = for (Hit : Volume.Entity.FindOverlapHits(), Hit.TargetComponent = PlacedMesh) {Hit}
                if (PlacedHits.Length > 0) then return Fail("A placed sphere removed this frame is still overlapped")
                # Added and removed in the same frame: the body never gets a frame in the scene
                TransientMesh := Init_Sphere(Sim, VolumePos)
                TransientMesh.Body.SetGravityEnabled(false)
                TransientMesh.Body.SetCollidable(true)
                TransientMesh.Entity.RemoveFromParent()
                var TransientHits:[]overlap_hit = array{}
                set TransientHits = for (Hit : Volume.Entity.FindOverlapHits(), Hit.TargetComponent = TransientMesh) {Hit}
                if (TransientHits.Length > 0) then return Fail("A sphere added and removed in the same frame is still overlapped")
                # A placed dynamic sphere, floating in the volume with gravity off
                DynamicMesh := Init_Sphere(Sim, VolumePos)
                DynamicMesh.Body.SetGravityEnabled(false)
                DynamicMesh.Body.SetCollidable(true)
                DynamicMesh.Body.SetDynamic(true)
                Sleep(0.0)
                if (not DynamicMesh.Body.GetDynamic()?) then return Fail("Setup: SetDynamic(true) on the dynamic sphere did not take")
                var DynamicHits:[]overlap_hit = array{}
                set DynamicHits = for (Hit : Volume.Entity.FindOverlapHits(), Hit.TargetComponent = DynamicMesh) {Hit}
                if (DynamicHits.Length = 0) then return Fail("Setup: the placed dynamic sphere is not overlapped before being removed")
                DynamicMesh.Entity.RemoveFromParent()
                set DynamicHits = for (Hit : Volume.Entity.FindOverlapHits(), Hit.TargetComponent = DynamicMesh) {Hit}
                if (DynamicHits.Length > 0) then return Fail("A placed dynamic sphere removed this frame is still overlapped")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_SameFrameRemoveVisibleToSweepQuery<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The sweep travels 400 up from the query sphere; a sphere 300 up sits on the path, clear of the query sphere
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OnPathPos:vector3 = QueryPos + vector3{Up:=300.0}
                SweepDelta:vector3 = vector3{Up:=400.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                QueryMesh.Body.SetGravityEnabled(false)
                # A placed sphere: its body has been in the scene for a frame when it is removed
                PlacedMesh := Init_Sphere(Sim, OnPathPos)
                PlacedMesh.Body.SetGravityEnabled(false)
                Sleep(0.0)
                var PlacedHits:[]sweep_hit = array{}
                set PlacedHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = PlacedMesh) {Hit}
                if (PlacedHits.Length = 0) then return Fail("Setup: the placed sphere is not hit before being removed")
                PlacedMesh.Entity.RemoveFromParent()
                set PlacedHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = PlacedMesh) {Hit}
                if (PlacedHits.Length > 0) then return Fail("A placed sphere removed this frame is still hit")
                # Added and removed in the same frame: the body never gets a frame in the scene
                TransientMesh := Init_Sphere(Sim, OnPathPos)
                TransientMesh.Body.SetGravityEnabled(false)
                TransientMesh.Entity.RemoveFromParent()
                var TransientHits:[]sweep_hit = array{}
                set TransientHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = TransientMesh) {Hit}
                if (TransientHits.Length > 0) then return Fail("A sphere added and removed in the same frame is still hit")
                # A placed dynamic sphere, floating on the path with gravity off
                DynamicMesh := Init_Sphere(Sim, OnPathPos)
                DynamicMesh.Body.SetGravityEnabled(false)
                DynamicMesh.Body.SetCollidable(true)
                DynamicMesh.Body.SetDynamic(true)
                Sleep(0.0)
                if (not DynamicMesh.Body.GetDynamic()?) then return Fail("Setup: SetDynamic(true) on the dynamic sphere did not take")
                var DynamicHits:[]sweep_hit = array{}
                set DynamicHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = DynamicMesh) {Hit}
                if (DynamicHits.Length = 0) then return Fail("Setup: the placed dynamic sphere is not hit before being removed")
                DynamicMesh.Entity.RemoveFromParent()
                set DynamicHits = for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta), Hit.TargetComponent = DynamicMesh) {Hit}
                if (DynamicHits.Length > 0) then return Fail("A placed dynamic sphere removed this frame is still hit")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # FORT-944769: queries that place an entity at a transform must use the scale of that transform, and must keep
        # each physics body at its transform relative to the entity. The Sphere asset has a 50 unit radius.
        # ----------------------------------------------------------------------

        # Spheres with centers 300 apart do not overlap at scale 1, but do when the query sphere has scale 10
        @experimental
        Test_FindOverlapHits_UsesQueryScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                TargetPos:vector3 = QueryPos + vector3{Left:=300.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                TargetMesh := Init_Sphere(Sim, TargetPos)
                QueryMesh.Body.SetGravityEnabled(false)
                TargetMesh.Body.SetGravityEnabled(false)
                # Let the bodies register
                Sleep(0.0)
                UnscaledTransform:transform = transform{Translation:=QueryPos}
                UnscaledHits := for (Hit : QueryMesh.Entity.FindOverlapHits(UnscaledTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: the spheres overlap at scale 1")
                ScaledTransform:transform = transform{Translation:=QueryPos, Scale:=vector3{Left:=10.0, Up:=10.0, Forward:=10.0}}
                ScaledHits := for (Hit : QueryMesh.Entity.FindOverlapHits(ScaledTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (ScaledHits.Length = 0) then return Fail("FindOverlapHits ignored the scale of the query transform")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The query sphere has scale 10, so a query at the scale of the entity overlaps a sphere 300 away. A query with
        # scale 1 must not overlap it, because the scale of the query transform replaces the scale of the entity. The
        # query sphere is 2000 away from the target, so the two bodies do not overlap and push each other apart.
        @experimental
        Test_FindOverlapHits_QueryScaleReplacesEntityScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                EntityPos:vector3 = QueryPos + vector3{Forward:=2000.0}
                TargetPos:vector3 = QueryPos + vector3{Left:=300.0}
                EntityScale:vector3 = vector3{Left:=10.0, Up:=10.0, Forward:=10.0}
                QueryMesh := Init_Sphere(Sim, EntityPos, ?Scale:=EntityScale)
                TargetMesh := Init_Sphere(Sim, TargetPos)
                QueryMesh.Body.SetGravityEnabled(false)
                TargetMesh.Body.SetGravityEnabled(false)
                # Let the bodies register
                Sleep(0.0)
                EntityScaleTransform:transform = transform{Translation:=QueryPos, Scale:=EntityScale}
                EntityScaleHits := for (Hit : QueryMesh.Entity.FindOverlapHits(EntityScaleTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (EntityScaleHits.Length = 0) then return Fail("Setup: a query at the scale of the entity does not overlap the target")
                UnscaledTransform:transform = transform{Translation:=QueryPos}
                UnscaledHits := for (Hit : QueryMesh.Entity.FindOverlapHits(UnscaledTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("FindOverlapHits used the scale of the entity, and not the scale of the query transform")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The sweep travels 1200 up. The target is 300 to the side of the path and 1000 up, so a sweep at scale 1 misses
        # it, and a sweep at scale 10 hits it. The target is too far away to overlap the query sphere at the start.
        @experimental
        Test_FindSweepHits_UsesQueryScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                TargetPos:vector3 = QueryPos + vector3{Left:=300.0, Up:=1000.0}
                SweepDelta:vector3 = vector3{Up:=1200.0}
                QueryMesh := Init_Sphere(Sim, QueryPos)
                TargetMesh := Init_Sphere(Sim, TargetPos)
                QueryMesh.Body.SetGravityEnabled(false)
                TargetMesh.Body.SetGravityEnabled(false)
                # Let the bodies register
                Sleep(0.0)
                UnscaledTransform:transform = transform{Translation:=QueryPos}
                UnscaledHits := for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta, UnscaledTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: a sweep at scale 1 hits the target")
                ScaledTransform:transform = transform{Translation:=QueryPos, Scale:=vector3{Left:=10.0, Up:=10.0, Forward:=10.0}}
                ScaledHits := for (Hit : QueryMesh.Entity.FindSweepHits(SweepDelta, ScaledTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (ScaledHits.Length = 0) then return Fail("FindSweepHits ignored the scale of the start transform")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # One physics body always has the transform of its owner, so this test uses CountEntityOverlapRigidBodyHits to
        # pass an owner transform that is 300 along Left from the body. The query turns the owner by 180 degrees about
        # Up. The body must then be 300 along Left from the query position, where CorrectMesh is. If the calculation
        # is in the wrong order, the body is 300 along -Left from the query position, where IncorrectMesh is.
        @experimental
        Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                BodyPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                OwnerCurrentPos:vector3 = BodyPos + vector3{Left:=300.0}
                OwnerQueryPos:vector3 = BodyPos + vector3{Forward:=1000.0}
                CorrectPos:vector3 = OwnerQueryPos + vector3{Left:=300.0}
                IncorrectPos:vector3 = OwnerQueryPos + vector3{Left:=-300.0}
                QueryMesh := Init_Sphere(Sim, BodyPos)
                CorrectMesh := Init_Sphere(Sim, CorrectPos)
                IncorrectMesh := Init_Sphere(Sim, IncorrectPos)
                QueryMesh.Body.SetGravityEnabled(false)
                CorrectMesh.Body.SetGravityEnabled(false)
                IncorrectMesh.Body.SetGravityEnabled(false)
                # Let the bodies register
                Sleep(0.0)

                # Without an offset or a rotation, both orders of the calculation give the same result. This checks
                # that the hook finds an overlap at all.
                PlainHits := CountEntityOverlapRigidBodyHits(QueryMesh.Entity, transform{Translation:=CorrectPos}, transform{Translation:=BodyPos}, CorrectMesh.Entity)
                if (PlainHits < 0) then return Fail("Setup: the query sphere has no physics body")
                if (PlainHits = 0) then return Fail("Setup: a query at the position of CorrectMesh does not overlap it")

                OwnerCurrentTransform:transform = transform{Translation:=OwnerCurrentPos}
                OwnerQueryTransform:transform = transform:
                    Translation := OwnerQueryPos
                    Rotation := MakeRotationDegrees(vector3{Up:=1.0}, 180.0)
                CorrectHits := CountEntityOverlapRigidBodyHits(QueryMesh.Entity, OwnerQueryTransform, OwnerCurrentTransform, CorrectMesh.Entity)
                IncorrectHits := CountEntityOverlapRigidBodyHits(QueryMesh.Entity, OwnerQueryTransform, OwnerCurrentTransform, IncorrectMesh.Entity)
                if (IncorrectHits > 0) then return Fail("The query placed the physics body on the wrong side of the owner, so the transform calculation is in the wrong order")
                if (CorrectHits = 0) then return Fail("The query did not place the physics body at its transform relative to the owner")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # A collision_sphere has a 50 unit radius by default. At the query position it does not overlap a sphere 300
        # away at scale 1, but does at scale 10.
        @experimental
        Test_FindOverlapHits_VolumeUsesQueryScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                TargetPos:vector3 = QueryPos + vector3{Left:=300.0}
                TargetMesh := Init_Sphere(Sim, TargetPos)
                TargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_sphere = collision_sphere{}
                # Let the body register
                Sleep(0.0)
                AtTargetHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=TargetPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (AtTargetHits.Length = 0) then return Fail("Setup: the volume does not overlap the target at the position of the target")
                UnscaledHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=QueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: the volume overlaps the target at scale 1")
                ScaledTransform:transform = transform{Translation:=QueryPos, Scale:=vector3{Left:=10.0, Up:=10.0, Forward:=10.0}}
                ScaledHits := for (Hit : Sim.FindOverlapHits(ScaledTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (ScaledHits.Length = 0) then return Fail("FindOverlapHits ignored the scale of the query transform for a collision_volume")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # A collision_box with Extents of 300 along Left and 50 along Forward and Up. Extents is half the size of the
        # box, so the box reaches 300 along Left from its center. A sphere with a 50 unit radius must overlap the box
        # at 325 along Left from its center, and must not overlap it at 375. A negative extent gives the same box.
        @experimental
        Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                TargetPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                TargetMesh := Init_Sphere(Sim, TargetPos)
                TargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_box = collision_box{Extents := vector3{Left:=300.0, Up:=50.0, Forward:=50.0}}
                # Let the body register
                Sleep(0.0)
                NearTransform:transform = transform{Translation:=TargetPos + vector3{Left:=-325.0}}
                NearHits := for (Hit : Sim.FindOverlapHits(NearTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (NearHits.Length = 0) then return Fail("FindOverlapHits used a collision_box that is smaller than its Extents along Left")
                FarTransform:transform = transform{Translation:=TargetPos + vector3{Left:=-375.0}}
                FarHits := for (Hit : Sim.FindOverlapHits(FarTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (FarHits.Length > 0) then return Fail("FindOverlapHits used a collision_box that is larger than its Extents along Left")
                set Volume.Extents = vector3{Left:=-300.0, Up:=50.0, Forward:=50.0}
                NegativeHits := for (Hit : Sim.FindOverlapHits(NearTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (NegativeHits.Length = 0) then return Fail("FindOverlapHits used a collision_box that is smaller than Abs(Extents)")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # A collision_capsule along Up, with a 50 unit radius and a length of 400. A scale of 3 along Up makes it reach
        # the sphere 450 up. The radius must not change, so the capsule must not reach the sphere 150 along Left.
        @experimental
        Test_FindOverlapHits_CapsuleVolumeUsesQueryScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AxisTargetPos:vector3 = QueryPos + vector3{Up:=450.0}
                SideTargetPos:vector3 = QueryPos + vector3{Left:=150.0}
                AxisTargetMesh := Init_Sphere(Sim, AxisTargetPos)
                SideTargetMesh := Init_Sphere(Sim, SideTargetPos)
                AxisTargetMesh.Body.SetGravityEnabled(false)
                SideTargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_capsule = collision_capsule{}
                set Volume.Radius = 50.0
                set Volume.Length = 400.0
                # Let the bodies register
                Sleep(0.0)
                AtTargetHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=AxisTargetPos}, Volume), Hit.TargetComponent = AxisTargetMesh) {Hit}
                if (AtTargetHits.Length = 0) then return Fail("Setup: the capsule does not overlap the target at the position of the target")
                UnscaledHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=QueryPos}, Volume), Hit.TargetComponent = AxisTargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: the capsule overlaps the target on its axis at scale 1")
                ScaledTransform:transform = transform{Translation:=QueryPos, Scale:=vector3{Left:=1.0, Up:=3.0, Forward:=1.0}}
                AxisHits := for (Hit : Sim.FindOverlapHits(ScaledTransform, Volume), Hit.TargetComponent = AxisTargetMesh) {Hit}
                if (AxisHits.Length = 0) then return Fail("FindOverlapHits ignored the scale along the axis of a collision_capsule")
                SideHits := for (Hit : Sim.FindOverlapHits(ScaledTransform, Volume), Hit.TargetComponent = SideTargetMesh) {Hit}
                if (SideHits.Length > 0) then return Fail("FindOverlapHits scaled the radius of a collision_capsule by the scale along its axis")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # A collision_capsule along Up, with a 50 unit radius and a length of 400. A scale of 3 along Left and Forward
        # makes the radius 150, so the capsule reaches the sphere 175 along Left. The half height includes the radius,
        # and scales only by the scale along Up, so the capsule must not reach the sphere 325 up. A capsule in a
        # physics body scales in the same way.
        @experimental
        Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AxisTargetPos:vector3 = QueryPos + vector3{Up:=325.0}
                SideTargetPos:vector3 = QueryPos + vector3{Left:=175.0}
                AxisTargetMesh := Init_Sphere(Sim, AxisTargetPos)
                SideTargetMesh := Init_Sphere(Sim, SideTargetPos)
                AxisTargetMesh.Body.SetGravityEnabled(false)
                SideTargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_capsule = collision_capsule{}
                set Volume.Radius = 50.0
                set Volume.Length = 400.0
                # Let the bodies register
                Sleep(0.0)
                AtTargetHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=AxisTargetPos}, Volume), Hit.TargetComponent = AxisTargetMesh) {Hit}
                if (AtTargetHits.Length = 0) then return Fail("Setup: the capsule does not overlap the target at the position of the target")
                UnscaledHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=QueryPos}, Volume), Hit.TargetComponent = SideTargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: the capsule overlaps the target at its side at scale 1")
                ScaledTransform:transform = transform{Translation:=QueryPos, Scale:=vector3{Left:=3.0, Up:=1.0, Forward:=3.0}}
                SideHits := for (Hit : Sim.FindOverlapHits(ScaledTransform, Volume), Hit.TargetComponent = SideTargetMesh) {Hit}
                if (SideHits.Length = 0) then return Fail("FindOverlapHits ignored the scale of the radius of a collision_capsule")
                AxisHits := for (Hit : Sim.FindOverlapHits(ScaledTransform, Volume), Hit.TargetComponent = AxisTargetMesh) {Hit}
                if (AxisHits.Length > 0) then return Fail("FindOverlapHits changed the half height of a collision_capsule without a scale along its axis")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # A collision_capsule along Up, with a 50 unit radius and a length of 400. Length is the distance between the
        # centers of the end caps, so the capsule reaches 250 from its center. A sphere with a 50 unit radius must
        # overlap the capsule at 275 above its center, and must not overlap it at 325 above its center.
        @experimental
        Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                TargetPos:vector3 = vector3{Left:=0.0, Up:=450.0, Forward:=0.0} + LocationOffset
                TargetMesh := Init_Sphere(Sim, TargetPos)
                TargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_capsule = collision_capsule{}
                set Volume.Radius = 50.0
                set Volume.Length = 400.0
                # Let the bodies register
                Sleep(0.0)
                NearTransform:transform = transform{Translation:=TargetPos + vector3{Up:=-275.0}}
                NearHits := for (Hit : Sim.FindOverlapHits(NearTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (NearHits.Length = 0) then return Fail("FindOverlapHits used a collision_capsule that is shorter than its Length plus its end caps")
                FarTransform:transform = transform{Translation:=TargetPos + vector3{Up:=-325.0}}
                FarHits := for (Hit : Sim.FindOverlapHits(FarTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (FarHits.Length > 0) then return Fail("FindOverlapHits used a collision_capsule that is longer than its Length plus its end caps")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The sweep travels 1200 up. The target is 300 to the side of the path and 1000 up, so a collision_sphere with a
        # 50 unit radius misses it at scale 1, and hits it at scale 10.
        @experimental
        Test_FindSweepHits_VolumeUsesQueryScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                TargetPos:vector3 = QueryPos + vector3{Left:=300.0, Up:=1000.0}
                SweepDelta:vector3 = vector3{Up:=1200.0}
                TargetMesh := Init_Sphere(Sim, TargetPos)
                TargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_sphere = collision_sphere{}
                # Let the body register
                Sleep(0.0)
                OnPathStart:transform = transform{Translation:=TargetPos - vector3{Up:=600.0}}
                OnPathHits := for (Hit : Sim.FindSweepHits(SweepDelta, OnPathStart, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (OnPathHits.Length = 0) then return Fail("Setup: a sweep of the volume through the target does not hit it")
                UnscaledHits := for (Hit : Sim.FindSweepHits(SweepDelta, transform{Translation:=QueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: a sweep of the volume at scale 1 hits the target")
                ScaledTransform:transform = transform{Translation:=QueryPos, Scale:=vector3{Left:=10.0, Up:=10.0, Forward:=10.0}}
                ScaledHits := for (Hit : Sim.FindSweepHits(SweepDelta, ScaledTransform, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (ScaledHits.Length = 0) then return Fail("FindSweepHits ignored the scale of the start transform for a collision_volume")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The query sphere has a non-uniform scale (2 along Forward). A physics body with a sphere uses the smallest
        # component of its scale for all its shapes, so the sphere still has a 50 unit radius. A query at the scale of
        # the entity overlaps a sphere 90 away. A query with scale 1 must also use a 50 unit radius, and must overlap
        # the same sphere. The query sphere is 2000 away from the target, so the two bodies do not overlap and push
        # each other apart.
        @experimental
        Test_FindOverlapHits_NonUniformEntityScale<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                QueryPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                EntityPos:vector3 = QueryPos + vector3{Forward:=2000.0}
                TargetPos:vector3 = QueryPos + vector3{Left:=90.0}
                EntityScale:vector3 = vector3{Left:=1.0, Up:=1.0, Forward:=2.0}
                QueryMesh := Init_Sphere(Sim, EntityPos, ?Scale:=EntityScale)
                TargetMesh := Init_Sphere(Sim, TargetPos)
                QueryMesh.Body.SetGravityEnabled(false)
                TargetMesh.Body.SetGravityEnabled(false)
                # Let the bodies register
                Sleep(0.0)
                EntityScaleTransform:transform = transform{Translation:=QueryPos, Scale:=EntityScale}
                EntityScaleHits := for (Hit : QueryMesh.Entity.FindOverlapHits(EntityScaleTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (EntityScaleHits.Length = 0) then return Fail("Setup: a query at the scale of the entity does not overlap the target")
                UnscaledTransform:transform = transform{Translation:=QueryPos}
                UnscaledHits := for (Hit : QueryMesh.Entity.FindOverlapHits(UnscaledTransform), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length = 0) then return Fail("FindOverlapHits with scale 1 used the wrong sphere radius for an entity with a non-uniform scale")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The next tests change the scale of an entity after its physics body exists. This makes
        # FBodyInstance::UpdateBodyScale rebuild the shapes of the body.

        # A collision_sphere with a 50 unit radius, 200 from the center of the target sphere, does not overlap the
        # target at scale 1. At scale 4 the target has a 200 unit radius, so the volume overlaps it.
        @experimental
        Test_EntityScaleChange_ScalesSphereBody<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                TargetPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                QueryPos:vector3 = TargetPos + vector3{Left:=200.0}
                TargetMesh := Init_Sphere(Sim, TargetPos)
                TargetMesh.Body.SetGravityEnabled(false)
                Volume:collision_sphere = collision_sphere{}
                # Let the body register
                Sleep(0.0)
                UnscaledHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=QueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: the volume overlaps the target at scale 1")
                TargetMesh.Entity.SetLocalTransform(transform{Translation:=TargetPos, Scale:=vector3{Left:=4.0, Up:=4.0, Forward:=4.0}})
                # Let the scale change reach the physics scene
                Sleep(0.0)
                ScaledHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=QueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (ScaledHits.Length = 0) then return Fail("The physics body of the sphere did not get the new scale of the entity")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # The Cube asset is 100 units across. The target cube gets a scale of 4 along Left only, so it extends 200
        # along Left and stays 50 along Up. A collision_sphere with a 50 unit radius, 200 along Left from the center,
        # must overlap the cube after the scale change. The same volume 200 along Up must not overlap the cube.
        @experimental
        Test_EntityScaleChange_ScalesCubeBody<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                TargetPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                LeftQueryPos:vector3 = TargetPos + vector3{Left:=200.0}
                UpQueryPos:vector3 = TargetPos + vector3{Up:=200.0}
                TargetMesh := Init_Ground(Sim, ?Translation:=TargetPos, ?Scale:=vector3{Left:=1.0, Up:=1.0, Forward:=1.0})
                Volume:collision_sphere = collision_sphere{}
                # Let the body register
                Sleep(0.0)
                UnscaledHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=LeftQueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (UnscaledHits.Length > 0) then return Fail("Setup: the volume overlaps the target at scale 1")
                TargetMesh.Entity.SetLocalTransform(transform{Translation:=TargetPos, Scale:=vector3{Left:=4.0, Up:=1.0, Forward:=1.0}})
                # Let the scale change reach the physics scene
                Sleep(0.0)
                LeftHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=LeftQueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (LeftHits.Length = 0) then return Fail("The physics body of the cube did not get the new scale of the entity")
                UpHits := for (Hit : Sim.FindOverlapHits(transform{Translation:=UpQueryPos}, Volume), Hit.TargetComponent = TargetMesh) {Hit}
                if (UpHits.Length > 0) then return Fail("The physics body of the cube got a scale along Up, but the entity has a scale only along Left")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # mesh_component EntityExitedEvent after a same-frame add + move
        # Two specs that differ only in which sphere listens: the stationary one (the MeshComponentTestSuite
        # TestMeshComponent_EntityExitedEvent shape) or the moved one (its TestSpawnedMeshComponent twin).
        # ----------------------------------------------------------------------

        @experimental
        var EntityEnteredCount<private>:int = 0

        @experimental
        Test_OnEntityEntered<private>(EnteredEntity:entity):void =
            set EntityEnteredCount += 1

        @experimental
        var EntityExitedCount<private>:int = 0

        @experimental
        Test_OnEntityExited<private>(ExitedEntity:entity):void =
            set EntityExitedCount += 1

        # Polls the exit counter for up to MaxSeconds, like the test framework's event handler mock Await; false on timeout
        @experimental
        AwaitEntityExited<private>(MaxSeconds:float)<suspends>:logic =
            var Elapsed:float = 0.0
            loop:
                if (EntityExitedCount > 0):
                    return true
                if (Elapsed >= MaxSeconds):
                    return false
                Sleep(0.1)
                set Elapsed += 0.1

        @experimental
        Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # A placed listener sphere; its body has been in the scene for a frame when the mover arrives
                ListenerPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AwayPos:vector3 = ListenerPos + vector3{Left:=500.0}
                ListenerMesh := Init_Sphere(Sim, ListenerPos)
                ListenerMesh.Body.SetGravityEnabled(false)
                set EntityEnteredCount = 0
                set EntityExitedCount = 0
                set TestEventListeners += array{ ListenerMesh.EntityEnteredEvent.Subscribe(Test_OnEntityEntered) }
                set TestEventListeners += array{ ListenerMesh.EntityExitedEvent.Subscribe(Test_OnEntityExited) }
                Sleep(0.0)
                # Same frame: add a sphere on top of the listener, then move it away, no sleep in between
                # The next frame start delivers the mover's deferred transform signal ahead of the detector's query,
                # so the detector never sees the spawn pose: no enter, hence no exit
                MoverMesh := Init_Sphere(Sim, ListenerPos)
                MoverMesh.Body.SetGravityEnabled(false)
                if (EntityEnteredCount + EntityExitedCount > 0) then return Fail("Setup: an event fired before the mover was moved (entered {EntityEnteredCount}, exited {EntityExitedCount})")
                MoverMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                SawExit:logic = AwaitEntityExited(0.5)
                if (SawExit? or EntityEnteredCount > 0) then return Fail("The stationary listener saw the mover at its spawn pose (entered {EntityEnteredCount}, exited {EntityExitedCount})")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The has_collision twin of Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover.
                # The overlap detector flushes the transform pushes before its query too,
                # so it reads the mover away and never at its spawn pose.
                ListenerPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AwayPos:vector3 = ListenerPos + vector3{Left:=500.0}
                ListenerMesh := Init_Sphere(Sim, ListenerPos)
                ListenerMesh.Body.SetGravityEnabled(false)
                ListenerMesh.Body.SetCollidable(true)
                set OverlapHistory = array{}
                set TestEventListeners += array{ ListenerMesh.Body.GetBeginOverlapEvent().Subscribe(Test_Overlap_Entered) }
                set TestEventListeners += array{ ListenerMesh.Body.GetEndOverlapEvent().Subscribe(Test_Overlap_Exited) }
                Sleep(0.0)
                # Same frame: add a sphere on top of the listener, then move it away, no sleep in between
                MoverMesh := Init_Sphere(Sim, ListenerPos)
                MoverMesh.Body.SetGravityEnabled(false)
                MoverMesh.Body.SetCollidable(true)
                if (OverlapHistory.Length > 0) then return Fail("Setup: an overlap event fired before the mover was moved")
                MoverMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                Sleep(0.5)
                if (OverlapHistory.Length > 0) then return Fail("The overlap listener saw {OverlapHistory.Length} event(s) for a mover it should never have seen at its spawn pose")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_MoverSeesOwnSameFrameAddedExit<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Same layout, but the moved sphere is the one listening
                AnchorPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AwayPos:vector3 = AnchorPos + vector3{Left:=500.0}
                AnchorMesh := Init_Sphere(Sim, AnchorPos)
                AnchorMesh.Body.SetGravityEnabled(false)
                set EntityExitedCount = 0
                Sleep(0.0)
                MoverMesh := Init_Sphere(Sim, AnchorPos)
                MoverMesh.Body.SetGravityEnabled(false)
                set TestEventListeners += array{ MoverMesh.EntityExitedEvent.Subscribe(Test_OnEntityExited) }
                if (EntityExitedCount > 0) then return Fail("Setup: an exit fired before the mover was moved")
                MoverMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                SawExit:logic = AwaitEntityExited(2.0)
                if (not SawExit?) then return Fail("The moved listener never saw its own exit (count {EntityExitedCount})")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Isolation variant A: the mover is placed for a frame before it moves (rules placement latency in or out)
        @experimental
        Test_StationaryListenerSeesPlacedMoverExit<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                ListenerPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AwayPos:vector3 = ListenerPos + vector3{Left:=500.0}
                ListenerMesh := Init_Sphere(Sim, ListenerPos)
                ListenerMesh.Body.SetGravityEnabled(false)
                set EntityExitedCount = 0
                set TestEventListeners += array{ ListenerMesh.EntityExitedEvent.Subscribe(Test_OnEntityExited) }
                Sleep(0.0)
                MoverMesh := Init_Sphere(Sim, ListenerPos)
                MoverMesh.Body.SetGravityEnabled(false)
                # Let the mover's body and push node place before moving it
                Sleep(0.0)
                if (EntityExitedCount > 0) then return Fail("Setup: an exit fired before the mover was moved")
                MoverMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                SawExit:logic = AwaitEntityExited(2.0)
                if (not SawExit?) then return Fail("The stationary listener never saw the placed mover exit (count {EntityExitedCount})")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Isolation variant B: both bodies placed first, the listener subscribes afterwards (rules the subscribe-time seed in or out)
        @experimental
        Test_LateListenerSeesPlacedMoverExit<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                ListenerPos:vector3 = vector3{Left:=0.0, Up:=150.0, Forward:=0.0} + LocationOffset
                AwayPos:vector3 = ListenerPos + vector3{Left:=500.0}
                ListenerMesh := Init_Sphere(Sim, ListenerPos)
                ListenerMesh.Body.SetGravityEnabled(false)
                MoverMesh := Init_Sphere(Sim, ListenerPos)
                MoverMesh.Body.SetGravityEnabled(false)
                Sleep(0.0)
                set EntityExitedCount = 0
                set TestEventListeners += array{ ListenerMesh.EntityExitedEvent.Subscribe(Test_OnEntityExited) }
                Sleep(0.0)
                if (EntityExitedCount > 0) then return Fail("Setup: an exit fired before the mover was moved")
                MoverMesh.Entity.SetGlobalTransform(transform{Translation:=AwayPos})
                SawExit:logic = AwaitEntityExited(2.0)
                if (not SawExit?) then return Fail("The late listener never saw the placed mover exit (count {EntityExitedCount})")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # has_collision
        # ----------------------------------------------------------------------

        # Enters and exits only, shared by the Test_SourceMeshPart_*/Test_TargetMeshPart_* testcases.
        # Test_CollisionEvents keeps its own Test_CollisionEvents_HitsHistory, which records continuing
        # collisions too.
        @experimental
        var HitsHistoryEnteredExited<private>:[]hit_history_entry = array{}

        @experimental
        GeneratorToHitsEntries<private>(Hits:generator(collision_hit), Type:hit_history_type):[]hit_history_entry = 
            return for(Hit : Hits) do hit_history_entry{Type:=Type, Hit:=Hit}

        @experimental
        Test_CollisionEvents_CollisionEntered<private>(Hits:generator(collision_hit)):void = 
            set HitsHistoryEnteredExited += GeneratorToHitsEntries(Hits, hit_history_type.CollisionEntered)

        @experimental
        Test_CollisionEvents_CollisionExited<private>(Hits:generator(collision_hit)):void =
            set HitsHistoryEnteredExited += GeneratorToHitsEntries(Hits, hit_history_type.CollisionExited)

        @experimental
        var OverlapHistory<private>:[]overlap_history_entry = array{}

        @experimental
        GeneratorToOverlapEntries<private>(Hits:generator(overlap_hit), Type:overlap_history_type):[]overlap_history_entry =
            return for(Hit : Hits) do overlap_history_entry{Type:=Type, Hit:=Hit}

        @experimental
        Test_Overlap_Entered<private>(Hits:generator(overlap_hit)):void =
            set OverlapHistory += GeneratorToOverlapEntries(Hits, overlap_history_type.OverlapEntered)

        @experimental
        Test_Overlap_Exited<private>(Hits:generator(overlap_hit)):void =
            set OverlapHistory += GeneratorToOverlapEntries(Hits, overlap_history_type.OverlapExited)

        @experimental
        GatherTest_CollisionEvents_HitsHistoryDebugInfo<epic_internal>():string =
            var Ret:string = "\n"
            CollisionEnteredCount:int = (for(Hit : Test_CollisionEvents_HitsHistory, Hit.Type = hit_history_type.CollisionEntered) do Hit).Length
            CollisionExitedCount:int = (for(Hit : Test_CollisionEvents_HitsHistory, Hit.Type = hit_history_type.CollisionExited) do Hit).Length
            CollisionCount:int = (for(Hit : Test_CollisionEvents_HitsHistory, Hit.Type = hit_history_type.Collision) do Hit).Length
            set Ret += "CollisionEnteredCount: {CollisionEnteredCount}\n"
            set Ret += "CollisionExitedCount: {CollisionExitedCount}\n"
            set Ret += "CollisionCount: {CollisionCount}\n"

            var PrevEntry:string = "";
            var DuplicateCounter:int = 0

            for:
                I := 0..Test_CollisionEvents_HitsHistory.Length-1
                Hit := Test_CollisionEvents_HitsHistory[I]
            do:
                Type:string = case (Hit.Type):
                    hit_history_type.CollisionEntered => "CollisionEntered"
                    hit_history_type.Collision => "Collision"
                    hit_history_type.CollisionExited => "CollisionExited"
                    _ => "Unknown"
                # Read through SourceMeshHandle/TargetMeshHandle
                SourceComponent:string = if (C := Hit.Hit.SourceMeshHandle.GetComponent[]) then ToDiagnostic(C).String else "<no mesh_component>"
                SourceMeshPart:string = if (C := Hit.Hit.SourceMeshHandle.GetMeshPart[]) then ToDiagnostic(C).String else "<no mesh_part>"
                TargetComponent:string = if (C := Hit.Hit.TargetMeshHandle.GetComponent[]) then ToDiagnostic(C).String else "<no mesh_component>"
                TargetMeshPart:string = if (C := Hit.Hit.TargetMeshHandle.GetMeshPart[]) then ToDiagnostic(C).String else "<no mesh_part>"
                var NewEntry:string = ""
                set NewEntry += "Type: {Type}:\n"
                set NewEntry += "Source component: {SourceComponent}\n"
                set NewEntry += "Source mesh_part: {SourceMeshPart}\n"
                set NewEntry += "Target component: {TargetComponent}\n"
                set NewEntry += "Target mesh_part: {TargetMeshPart}\n"
                if(NewEntry <> PrevEntry):
                    if(DuplicateCounter > 1):
                        set Ret += "x{DuplicateCounter}\n"
                    set PrevEntry = NewEntry
                    set Ret += NewEntry
                    set DuplicateCounter = 0
                else:
                    set DuplicateCounter += 1
            if(DuplicateCounter > 1):
                set Ret += "x{DuplicateCounter}\n"
            return Ret

        # All collision events: Entered, exited, continuing.
        @experimental
        var Test_CollisionEvents_HitsHistory<private>:[]hit_history_entry = array{}
        @experimental
        Test_CollisionEvents_Gather_CollisionEvents_CollisionEntered<private>(Hits:generator(collision_hit)):void =
            set Test_CollisionEvents_HitsHistory += GeneratorToHitsEntries(Hits, hit_history_type.CollisionEntered)
        @experimental
        Test_CollisionEvents_Gather_CollisionEvents_CollisionEvent<private>(Hits:generator(collision_hit)):void =
            set Test_CollisionEvents_HitsHistory += GeneratorToHitsEntries(Hits, hit_history_type.Collision)
        @experimental
        Test_CollisionEvents_Gather_CollisionEvents_CollisionExited<private>(Hits:generator(collision_hit)):void =
            set Test_CollisionEvents_HitsHistory += GeneratorToHitsEntries(Hits, hit_history_type.CollisionExited)
        @experimental
        CollisionEventsTestImpl<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_Sphere(Sim, vector3{Left:=100.0,Up:=150.0} + LocationOffset)
                LeftRightGroundEntity:entity = entity{}
                Transform:transform = transform:
                    Translation := LocationOffset
                    Scale := vector3{Left:=100.0,Up:=1.0,Forward:=100.0}
                LeftRightGroundEntity.SetLocalTransform(Transform)
                LeftRightCubeMesh:left_right_cube_mesh_component = left_right_cube_mesh_component{Entity := LeftRightGroundEntity}
                LeftRightGroundEntity.AddComponents(array{LeftRightCubeMesh})
                Sim.AddEntities(array{LeftRightGroundEntity})
                # Add the created LeftRightGroundEntity to be cleaned up after test execution.
                set TestEntities += array{LeftRightGroundEntity}
                # Run
                SphereMesh.Body.SetDynamic(true)
                # Only subscribe once the system has come to rest
                block:
                    if(SphereMeshDyn := has_dynamics[SphereMesh.Body]):
                        Cond := cond_rest_timeout:
                            Dyn := SphereMeshDyn
                            Timeout := 5.0
                        CondSuccess:logic = Cond.Await()
                        if(not CondSuccess?) then return Fail("cond_rest_timeout timeout.")
                    else:
                        return Fail("SphereMesh.Body not has_dynamics.")
                set TestEventListeners += array{ SphereMesh.Body.GetBeginCollisionEvent().Subscribe(Test_CollisionEvents_Gather_CollisionEvents_CollisionEntered) }
                set TestEventListeners += array{ SphereMesh.Body.GetCollisionEvent().Subscribe(Test_CollisionEvents_Gather_CollisionEvents_CollisionEvent) }
                set TestEventListeners += array{ SphereMesh.Body.GetEndCollisionEvent().Subscribe(Test_CollisionEvents_Gather_CollisionEvents_CollisionExited) }
                # Starting from the left, roll to the right
                SphereMesh.Body.SetAngularVelocity(vector3{Forward:=20.0})
                # Wait until we roll from LeftRightCubeMesh.Left into LeftRightCubeMesh.Right
                block:
                    Cond := cond_comparison_timeout(entity, float):
                        Timeout := 5.0
                        Data := SphereMesh.Entity
                        GetA := EntityGetTransformLeftAxis
                        ABComparison := ABComparisonLtFloat
                        B := -100.0 + LocationOffset.Left
                    CondSuccess:logic = Cond.Await()
                    if(not CondSuccess?) then return Fail("cond_comparison_timeout EntityGetTransformLeftAxis timeout.")
                # Filtered arrays
                var Test_CollisionEvents_HitsHistoryEntered:[]hit_history_entry = for(Hit : Test_CollisionEvents_HitsHistory, Hit.Type = hit_history_type.CollisionEntered) do Hit
                var Test_CollisionEvents_HitsHistoryExited:[]hit_history_entry = for(Hit : Test_CollisionEvents_HitsHistory, Hit.Type = hit_history_type.CollisionExited) do Hit
                var Test_CollisionEvents_HitsHistoryCollision:[]hit_history_entry = for(Hit : Test_CollisionEvents_HitsHistory, Hit.Type = hit_history_type.Collision) do Hit
                if (Test_CollisionEvents_HitsHistoryEntered.Length = 0) then return Fail("CollisionEnteredEvent isn't triggering.")
                if (Test_CollisionEvents_HitsHistoryExited.Length = 0) then return Fail("CollisionExitedEvent isn't triggering.")
                if (Test_CollisionEvents_HitsHistoryCollision.Length = 0) then return Fail("CollisionEvent isn't triggering.")
                # We were at rest when we subscribed. Hence, we missed the LeftRightCubeMesh.Left "entered" event and should only
                # see an "entering LeftRightCubeMesh.Right" and "exiting LeftRightCubeMesh.Left", the order of which is undefined and so does not matter.
                if:
                    Test_CollisionEvents_HitsHistoryEntered.Length = 1
                    Test_CollisionEvents_HitsHistoryExited.Length = 1
                    EnteredHit := Test_CollisionEvents_HitsHistoryEntered[0]
                    ExitedHit := Test_CollisionEvents_HitsHistoryExited[0]
                then:
                    if (Test_CollisionEvents_HitsHistoryCollision.Length < 5) then return Fail("Fewer CollisionEvent's than expected.") # Dependent on tick rate, but it should be quite a few.
                    # Check mesh_part_handle data is filled
                    for:
                        I := 0..Test_CollisionEvents_HitsHistory.Length-1
                        Entry := Test_CollisionEvents_HitsHistory[I]
                    do:
                        # mesh_component's filled
                        if(SourceComponent := Entry.Hit.SourceMeshHandle.GetComponent[]):
                            if(SourceComponent <> SphereMesh) then return Fail("[{I}] Entry.Hit.SourceMeshHandle.GetComponent[] wasn't SphereMesh. SourceComponent = {ToDiagnostic(SourceComponent).String}. SphereMesh = {ToDiagnostic(SphereMesh).String}")
                        else return Fail("[{I}] Entry.Hit.SourceMeshHandle.GetComponent[] failed")
                        if(TargetComponent := Entry.Hit.TargetMeshHandle.GetComponent[]):
                            if(TargetComponent <> LeftRightCubeMesh) then return Fail("[{I}] Entry.Hit.TargetMeshHandle.GetComponent[] wasn't LeftRightCubeMesh. TargetComponent = {ToDiagnostic(TargetComponent).String}. LeftRightCubeMesh = {ToDiagnostic(LeftRightCubeMesh).String}")
                        else return Fail("[{I}] Entry.Hit.TargetMeshHandle.GetComponent[] failed")
                        # mesh_part's filled
                        if(SourceMeshPart := Entry.Hit.SourceMeshHandle.GetMeshPart[]):
                            if(SourceMeshPart <> SphereMesh.Body) then return Fail("[{I}] Entry.Hit.SourceMeshHandle.GetMeshPart[] wasn't SphereMesh.Body. SourceMeshPart = {ToDiagnostic(SourceMeshPart).String}. SphereMesh.Body = {ToDiagnostic(SphereMesh.Body).String}")
                        else return Fail("[{I}] Entry.Hit.SourceMeshHandle.GetMeshPart[] failed")
                        if(TargetMeshPart := Entry.Hit.TargetMeshHandle.GetMeshPart[]):
                            if(TargetMeshPart <> LeftRightCubeMesh.Left and TargetMeshPart <> LeftRightCubeMesh.Right) then return Fail("[{I}] Entry.Hit.TargetMeshHandle.GetMeshPart[] wasn't LeftRightCubeMesh.Left or LeftRightCubeMesh.Right. TargetMeshPart = {ToDiagnostic(TargetMeshPart).String}. LeftRightCubeMesh.Left = {ToDiagnostic(LeftRightCubeMesh.Left).String}. LeftRightCubeMesh.Right = {ToDiagnostic(LeftRightCubeMesh.Right).String}")
                        else return Fail("[{I}] Entry.Hit.TargetMeshHandle.GetMeshPart[] failed")
                else:
                    return Fail("Too many entered/exited. There should be one enter, one exit. Got: {Test_CollisionEvents_HitsHistoryEntered.Length} entered, {Test_CollisionEvents_HitsHistoryExited.Length} exit")
                return Succeed()
            return Fail("Failed to find simulation entity")
        @experimental
        Test_CollisionEvents<epic_internal>()<suspends>:test_physics_result =
            Ret:test_physics_result = CollisionEventsTestImpl()
            if(not Ret.Success?):
                set Ret.What += GatherTest_CollisionEvents_HitsHistoryDebugInfo()
            set Test_CollisionEvents_HitsHistory = array{}
            return Ret

        # Like Test_CollisionEvents, but testing that optimizations haven't broken the free fall case (subscribing while in motion)
        var Test_CollisionEvents_FreeFall_CollisionEnteredTriggered:logic = false
        @experimental
        Test_CollisionEvents_FreeFall_CollisionEntered<private>(Hits:generator(collision_hit)):void =
            set Test_CollisionEvents_FreeFall_CollisionEnteredTriggered = true
        var Test_CollisionEvents_FreeFall_CollisionTriggered:logic = false
        @experimental
        Test_CollisionEvents_FreeFall_Collision<private>(Hits:generator(collision_hit)):void =
            set Test_CollisionEvents_FreeFall_CollisionTriggered = true
        var Test_CollisionEvents_FreeFall_CollisionExitedTriggered:logic = false
        @experimental
        Test_CollisionEvents_FreeFall_CollisionExited<private>(Hits:generator(collision_hit)):void =
            set Test_CollisionEvents_FreeFall_CollisionExitedTriggered = true
        @experimental
        Test_CollisionEventsFreeFall<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereStartingPosition:vector3 := vector3{Left:=100.0,Up:=500.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, SphereStartingPosition)
                LeftRightGroundEntity:entity = entity{}
                Transform:transform = transform:
                    Translation := LocationOffset
                    Scale := vector3{Left:=100.0,Up:=1.0,Forward:=100.0}
                LeftRightGroundEntity.SetLocalTransform(Transform)
                LeftRightCubeMesh:left_right_cube_mesh_component = left_right_cube_mesh_component{Entity := LeftRightGroundEntity}
                LeftRightGroundEntity.AddComponents(array{LeftRightCubeMesh})
                Sim.AddEntities(array{LeftRightGroundEntity})
                # Add the created LeftRightGroundEntity to be cleaned up after test execution.
                set TestEntities += array{LeftRightGroundEntity}
                # Run
                SphereMesh.Body.SetDynamic(true)
                set TestEventListeners += array{ SphereMesh.Body.GetBeginCollisionEvent().Subscribe(Test_CollisionEvents_FreeFall_CollisionEntered) }
                set TestEventListeners += array{ SphereMesh.Body.GetCollisionEvent().Subscribe(Test_CollisionEvents_FreeFall_Collision) }
                set TestEventListeners += array{ SphereMesh.Body.GetEndCollisionEvent().Subscribe(Test_CollisionEvents_FreeFall_CollisionExited) }
                # Wait until physics has ticked a bit
                block:
                    Cond := cond_comparison_timeout(entity, float):
                        Timeout := 5.0
                        Data := SphereMesh.Entity
                        GetA := EntityGetTransformUpAxis
                        ABComparison := ABComparisonLtFloat
                        B := SphereStartingPosition.Up - 10.0
                    CondSuccess:logic = Cond.Await()
                    if(not CondSuccess?) then return Fail("cond_comparison_timeout EntityGetTransformLeftAxis timeout.")
                if(Test_CollisionEvents_FreeFall_CollisionEnteredTriggered?) then return Fail("Collision entered event triggered too early")
                if(Test_CollisionEvents_FreeFall_CollisionTriggered?) then return Fail("Collision event triggered too early")
                if(Test_CollisionEvents_FreeFall_CollisionExitedTriggered?) then return Fail("Collision exited event triggered too early")
                # Wait for the system to come to rest
                block:
                    if(SphereMeshDyn := has_dynamics[SphereMesh.Body]):
                        # Loosened from 0.01, which a resting body can jitter above (see AwaitDynamicRest)
                        Cond := cond_rest_timeout:
                            Dyn := SphereMeshDyn
                            Timeout := 5.0
                            Epsilon := 1.0
                        CondSuccess:logic = Cond.Await()
                        if(not CondSuccess?) then return Fail("cond_rest_timeout timeout.")
                    else:
                        return Fail("SphereMesh.Body not has_dynamics.")
                if(not Test_CollisionEvents_FreeFall_CollisionEnteredTriggered?) then return Fail("Collision entered event never triggered")
                if(not Test_CollisionEvents_FreeFall_CollisionTriggered?) then return Fail("Collision event never triggered")
                if(not Test_CollisionEvents_FreeFall_CollisionExitedTriggered?) then return Fail("Collision exited event never triggered")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Test collision events filtering to their relevant parts. Eg: If left_right_cube_mesh_component.Left collides, left_right_cube_mesh_component.Right doesn't fire its collision events.
        var CollisionEventMeshPartFiltering_WasLeftHit:logic = false
        var CollisionEventMeshPartFiltering_WasRightHit:logic = false
        @experimental
        CollisionEventMeshPartFiltering_LeftHit<private>(Hits:generator(collision_hit)):void = 
            set CollisionEventMeshPartFiltering_WasLeftHit = true
        @experimental
        CollisionEventMeshPartFiltering_RightHit<private>(Hits:generator(collision_hit)):void = 
            set CollisionEventMeshPartFiltering_WasRightHit = true
        @experimental 
        Test_CollisionEventMeshPartFiltering<epic_internal>()<suspends>:test_physics_result = 
            set CollisionEventMeshPartFiltering_WasLeftHit = false
            set CollisionEventMeshPartFiltering_WasRightHit = false
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereMesh := Init_Sphere(Sim, vector3{Left:=100.0,Up:=150.0} + LocationOffset)
                LeftRightGroundEntity:entity = entity{}
                Transform:transform = transform:
                    Translation := LocationOffset
                    Scale := vector3{Left:=100.0,Up:=1.0,Forward:=100.0}
                LeftRightGroundEntity.SetLocalTransform(Transform)
                LeftRightCubeMesh:left_right_cube_mesh_component = left_right_cube_mesh_component{Entity := LeftRightGroundEntity}
                LeftRightGroundEntity.AddComponents(array{LeftRightCubeMesh})
                Sim.AddEntities(array{LeftRightGroundEntity})
                set TestEntities += array{LeftRightGroundEntity}
                # Run
                SphereMesh.Body.SetDynamic(true)
                set TestEventListeners += array{ LeftRightCubeMesh.Left.GetBeginCollisionEvent().Subscribe(CollisionEventMeshPartFiltering_LeftHit) }
                set TestEventListeners += array{ LeftRightCubeMesh.Right.GetBeginCollisionEvent().Subscribe(CollisionEventMeshPartFiltering_RightHit) }
                block:
                    if(SphereMeshDyn := has_dynamics[SphereMesh.Body]):
                        # Loosened from 0.01, which a resting body can jitter above (see AwaitDynamicRest)
                        Cond := cond_rest_timeout:
                            Dyn := SphereMeshDyn
                            Timeout := 5.0
                            Epsilon := 1.0
                        CondSuccess:logic = Cond.Await()
                        if(not CondSuccess?) then return Fail("cond_rest_timeout timeout.")
                    else:
                        return Fail("SphereMesh.Body not has_dynamics.")
                if (CollisionEventMeshPartFiltering_WasLeftHit = false) then return Fail("LeftRightCubeMesh.Left collision event isn't triggering.")
                if (CollisionEventMeshPartFiltering_WasRightHit = true) then return Fail("LeftRightCubeMesh.Right collision event triggered when only LeftRightCubeMesh.Left's collision event should've.")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # When a mesh_part has has_collision but no shapes, do collision event API's correctly NO-OP?
        var CollisionEventNOOP_NOOPGotHit:logic = false
        var CollisionEventNOOP_ValidGotHit:logic = false
        @experimental
        CollisionEventNOOP_NOOP<private>(Hits:generator(collision_hit)):void = 
            set CollisionEventNOOP_NOOPGotHit = true
        @experimental
        CollisionEventNOOP_Valid<private>(Hits:generator(collision_hit)):void = 
            set CollisionEventNOOP_ValidGotHit = true
        @experimental
        Test_CollisionEventNOOP<epic_internal>()<suspends>:test_physics_result =
            set CollisionEventNOOP_NOOPGotHit = false
            set CollisionEventNOOP_ValidGotHit = false
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                NOOPEntity:entity = entity{}
                Transform:transform = transform:
                    Translation := LocationOffset
                    Scale := vector3{Left:=10.0, Up:=1.0, Forward:=10.0}
                NOOPEntity.SetLocalTransform(Transform)
                Mesh:association_noop_cube_mesh_component = association_noop_cube_mesh_component{Entity := NOOPEntity}
                NOOPEntity.AddComponents(array{Mesh})
                Sim.AddEntities(array{NOOPEntity})
                set TestEntities += array{NOOPEntity}
                SphereMesh := Init_Sphere(Sim, vector3{Up:=150.0} + LocationOffset)
                # Run
                if(SphereMeshDyn := has_dynamics[SphereMesh.Body]):
                    SphereMeshDyn.SetDynamic(true)
                    if:
                        ShapesCol := has_collision[Mesh.Shapes]
                        BodiesCol := has_collision[Mesh.Bodies]
                    then:
                        # BodiesCol has no associated shapes, so it shouldn't be capable of detecting collisions
                        set TestEventListeners += array{ BodiesCol.GetBeginCollisionEvent().Subscribe(CollisionEventNOOP_NOOP) }
                        # ShapesCol has associated shapes, so it should detect collisions
                        set TestEventListeners += array{ ShapesCol.GetBeginCollisionEvent().Subscribe(CollisionEventNOOP_Valid) }
                        block:
                            # Loosened from 0.01, which a resting body can jitter above (see AwaitDynamicRest)
                            Cond := cond_rest_timeout:
                                Dyn := SphereMeshDyn
                                Timeout := 5.0
                                Epsilon := 1.0
                            CondSuccess:logic = Cond.Await()
                            if(not CondSuccess?) then return Fail("cond_rest_timeout timeout.")
                        if (CollisionEventNOOP_NOOPGotHit = true) then return Fail("Mesh.Bodies' collision events didn't NOOP despite having no associated shapes.")
                        if (CollisionEventNOOP_ValidGotHit = false) then return Fail("Mesh.Shapes' collision events NOOP despite having associated shapes.")
                    else return Fail("association_noop_cube_mesh_component doesn't have expected Mesh Parts")
                else return Fail("SphereMesh.Body not has_dynamics.")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        SpawnRestitutionTest<epic_internal>():?tuple(test_physics_sphere_mesh_component, test_physics_sphere_mesh_component, test_physics_cube_mesh_component) =
            var Ret:?tuple(test_physics_sphere_mesh_component, test_physics_sphere_mesh_component, test_physics_cube_mesh_component) = false
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                Sphere1 := Init_Sphere(Sim, vector3{Left:=0.0,Up:=700.0,Forward:=0.0} + LocationOffset)
                Sphere2 := Init_Sphere(Sim, vector3{Left:=300.0,Up:=700.0,Forward:=0.0} + LocationOffset)
                Ground := Init_Ground(Sim, ?Translation:=LocationOffset)
                # Run
                BouncyVerseMat:collision_material := collision_material{Restitution:=1.0}
                NormalVerseMat:collision_material := collision_material{Restitution:=0.5}
                Ground.Body.SetCollisionMaterial(collision_material{Restitution:=0.5})
                Sphere1.Body.SetCollisionMaterial(NormalVerseMat)
                Sphere2.Body.SetCollisionMaterial(NormalVerseMat)
                Sphere1.Body.SetDynamic(true)
                Sphere2.Body.SetDynamic(true)
                Sphere1.Body.SetLinearVelocity(vector3{Up:=-7.0})
                Sphere2.Body.SetLinearVelocity(vector3{Up:=-7.0})
                set Ret = option{(Sphere1, Sphere2, Ground)}
            return Ret

        @experimental
        RestitutionTestRecordMaxHeights<epic_internal>(Sphere1:test_physics_sphere_mesh_component, Sphere2:test_physics_sphere_mesh_component)<suspends>:tuple(float, float) =
            loop: # Wait until the rigids bounce
                VerticalVel:float := Sphere1.Body.GetLinearVelocity().Up
                if(VerticalVel <= 0.0):
                    Sleep(0.0)
                else break
            var Sphere1MaxHeight:float = -999.0 + LocationOffset.Up
            var Sphere2MaxHeight:float = -999.0 + LocationOffset.Up
            var Sphere1MeasurementDone:logic = false
            var Sphere2MeasurementDone:logic = false
            loop: # Record max height
                Height1:float := Sphere1.Entity.GetGlobalTransform().Translation.Up
                Height2:float := Sphere2.Entity.GetGlobalTransform().Translation.Up
                if(Height1 > Sphere1MaxHeight):
                    set Sphere1MaxHeight = Height1
                else set Sphere1MeasurementDone = true
                if(Height2 > Sphere2MaxHeight):
                    set Sphere2MaxHeight = Height2
                else set Sphere2MeasurementDone = true
                if:
                    Sphere1MeasurementDone = true
                    Sphere2MeasurementDone = true
                then break
                Sleep(0.1)
            return (Sphere1MaxHeight, Sphere2MaxHeight)

        @experimental
        Test_Collision_Material<epic_internal>()<suspends>:test_physics_result =
            Ret := SpawnRestitutionTest()
            if:
                RetVals := Ret?
            then:
                Sphere1 := RetVals(0)
                Sphere2 := RetVals(1)
                Ground := RetVals(2)
                Ground.Body.SetCollisionMaterial(collision_material{Restitution:=0.5})
                Sphere1.Body.SetCollisionMaterial(collision_material{Restitution:=1.0}) # Bouncier
                Sphere2.Body.SetCollisionMaterial(collision_material{Restitution:=0.5}) 
                MaxHeightsRet := RestitutionTestRecordMaxHeights(Sphere1, Sphere2)
                Sphere1MaxHeight := MaxHeightsRet(0)
                Sphere2MaxHeight := MaxHeightsRet(1)
                # Sphere1 should bounce higher because of its higher restitution 
                if(Sphere1MaxHeight <= Sphere2MaxHeight) then return Fail("Restitution didn't work. Sphere1MaxHeight: {Sphere1MaxHeight}, Sphere2MaxHeight: {Sphere2MaxHeight}")
                return Succeed()
            return Fail("Failed to SpawnRestitutionTest")

        @experimental
        Test_OverlapEnteredEventFires<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Position sphere inside the ground so they overlap from the first tick
                StartingPos:vector3 = vector3{Left:=0.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartingPos)
                GroundMesh := Init_Ground(Sim, ?Translation:=LocationOffset)
                # SetCollidable gates FindOverlaps; must be enabled before subscribing (see comment in HasCollisionInterface.cpp)
                SphereMesh.Body.SetCollidable(true)
                GroundMesh.Body.SetCollidable(true)
                set OverlapHistory = array{}
                set TestEventListeners += array{ SphereMesh.Body.GetBeginOverlapEvent().Subscribe(Test_Overlap_Entered) }
                Sleep(0.5)
                if (OverlapHistory.Length = 0) then return Fail("Expected OverlapEntered to fire within 0.5s but got 0 events")
                return Succeed(?AdditionalInfo := "Received {OverlapHistory.Length} OverlapEntered event(s)")
            return Fail("Failed to find simulation entity")

        @experimental
        Test_OverlapExitedEventFires<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                StartingPos:vector3 = vector3{Left:=0.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartingPos)
                GroundMesh := Init_Ground(Sim, ?Translation:=LocationOffset)
                SphereMesh.Body.SetCollidable(true)
                GroundMesh.Body.SetCollidable(true)
                set OverlapHistory = array{}
                set TestEventListeners += array{ SphereMesh.Body.GetBeginOverlapEvent().Subscribe(Test_Overlap_Entered) }
                set TestEventListeners += array{ SphereMesh.Body.GetEndOverlapEvent().Subscribe(Test_Overlap_Exited) }
                # Wait for the initial Entered so we know subscription + overlap is wired up
                Sleep(0.5)
                if (OverlapHistory.Length = 0) then return Fail("Expected initial OverlapEntered but got nothing")
                # Teleport sphere far away to force an Exited
                FarTransform:transform = transform:
                    Translation := vector3{Left:=100000.0, Up:=100000.0, Forward:=100000.0} + LocationOffset
                SphereMesh.Entity.SetLocalTransform(FarTransform)
                Sleep(0.5)
                var FoundExited:logic = false
                for (Entry : OverlapHistory):
                    if (Entry.Type = overlap_history_type.OverlapExited):
                        set FoundExited = true
                if (not FoundExited?) then return Fail("Expected OverlapExited after teleport. History length: {OverlapHistory.Length}")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_OverlapPerMeshPartScoping<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Wide two-mesh_part ground. At scale 100 the ground spans Left=-50..+50, split at Left=0.
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                # Default-scale sphere (radius ~50). At Left=+60 it spans Left=+10..+110 — overlaps only the Left half.
                # At Left=-60 it spans Left=-10..-110 — overlaps only the Right half.
                LeftHalfPos:vector3 = vector3{Left:=60.0, Up:=0.0, Forward:=0.0} + LocationOffset
                RightHalfPos:vector3 = vector3{Left:=-60.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, LeftHalfPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                set OverlapHistory = array{}
                # Subscribe ONLY to Left. Right is intentionally not subscribed — this is the scoping guarantee under test.
                set TestEventListeners += array{ LeftRightCube.Left.GetBeginOverlapEvent().Subscribe(Test_Overlap_Entered) }
                set TestEventListeners += array{ LeftRightCube.Left.GetEndOverlapEvent().Subscribe(Test_Overlap_Exited) }
                # Phase 1: sphere sitting on Left half. Expect Left.OverlapEntered, no Exited.
                Sleep(0.5)
                var Phase1Entered:int = 0
                var Phase1Exited:int = 0
                for (Entry : OverlapHistory):
                    case(Entry.Type):
                        overlap_history_type.OverlapEntered => set Phase1Entered += 1
                        overlap_history_type.OverlapExited => set Phase1Exited += 1
                        _ => {}
                if (Phase1Entered = 0) then return Fail("Phase 1: expected Left.OverlapEntered while sphere overlaps Left half")
                if (Phase1Exited > 0) then return Fail("Phase 1: unexpected Left.OverlapExited while sphere still on Left half")
                # Phase 2: teleport sphere to Right half. Expect Left.OverlapExited, no new Entered on Left.
                RightTransform:transform = transform:
                    Translation := RightHalfPos
                SphereMesh.Entity.SetLocalTransform(RightTransform)
                set OverlapHistory = array{}
                Sleep(0.5)
                var Phase2Entered:int = 0
                var Phase2Exited:int = 0
                for (Entry : OverlapHistory):
                    case(Entry.Type):
                        overlap_history_type.OverlapEntered => set Phase2Entered += 1
                        overlap_history_type.OverlapExited => set Phase2Exited += 1
                        _ => {}
                if (Phase2Exited = 0) then return Fail("Phase 2: expected Left.OverlapExited after sphere moved to Right half")
                if (Phase2Entered > 0) then return Fail("Phase 2: unexpected Left.OverlapEntered after sphere moved to Right half (event leaked from Right mesh_part)")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_OverlapHitPayload<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                LeftHalfPos:vector3 = vector3{Left:=60.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, LeftHalfPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                set OverlapHistory = array{}
                set TestEventListeners += array{ LeftRightCube.Left.GetBeginOverlapEvent().Subscribe(Test_Overlap_Entered) }
                Sleep(0.5)
                if (OverlapHistory.Length = 0) then return Fail("Expected at least one OverlapEntered event")
                # Subscription is on LeftRightCube.Left, so the payload's Source side should refer to LeftRightCube,
                # and the Target side should refer to the sphere.
                if:
                    First := OverlapHistory[0]
                then:
                    Hit := First.Hit
                    if:
                        Src := Hit.SourceMeshHandle.GetComponent[]
                    then:
                        if (Src <> LeftRightCube) then return Fail("Expected SourceMeshHandle's component to be LeftRightCube")
                    else:
                        return Fail("SourceMeshHandle had no accessible mesh_component; expected LeftRightCube")
                    if:
                        Tgt := Hit.TargetMeshHandle.GetComponent[]
                    then:
                        if (Tgt <> SphereMesh) then return Fail("Expected TargetMeshHandle's component to be SphereMesh")
                    else:
                        return Fail("TargetMeshHandle had no accessible mesh_component; expected SphereMesh")
                else:
                    return Fail("OverlapHistory[0] was unexpectedly empty")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # An overlap against one half of the LeftRightCube should name that half and only that half,
        # exactly as the equivalent sweep does in Test_FindSweepHits_MeshParts.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_FindOverlapHits_MeshParts<epic_internal>()<suspends>:test_physics_result =
            # Skipped: overlap results carry a -1 shape index, so only mesh_parts claiming the whole body
            # are returned, and the LeftRightCube's halves claim shapes. The target part comes back unset
            # and the assertions below cannot pass. The old behaviour of returning every part could not
            # pass either - it named Right when the sphere only overlapped Left, which is why this was
            # disabled originally. Re-enable once overlaps report the shape (see the TODO in
            # CollisionQuery.cpp's ResolveTargetMeshParts); the body below is written for that end state.
            # Test_TargetMeshPart_UnsetForOverlapQuery pins current behaviour meanwhile.
            return Succeed(?AdditionalInfo := "Test_FindOverlapHits_MeshParts is disabled skipping...")
            <#
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # LeftRightCube spans Left=-50..+50 at scale 100, split at Left=0.
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                # Sphere at Left=+60 spans Left=+10..+110, so it overlaps only the Left mesh_part.
                SpherePos:vector3 = vector3{Left:=60.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, SpherePos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                # Allow bodies to register before querying.
                Sleep(0.1)
                var SawLeftRightCubeHit:logic = false
                var FoundLeft:logic = false
                var FoundRight:logic = false
                for (Hit : SphereMesh.Entity.FindOverlapHits()):
                    if (Hit.TargetComponent = LeftRightCube):
                        set SawLeftRightCubeHit = true
                        # The hit mesh_part is on TargetMeshHandle, not collision_element.
                        if:
                            TargetPart := Hit.TargetMeshHandle.GetMeshPart[]
                        then:
                            if:
                                LeftPart := left_cube_mesh_part[TargetPart]
                            then:
                                set FoundLeft = true
                            if:
                                RightPart := right_cube_mesh_part[TargetPart]
                            then:
                                set FoundRight = true
                        else:
                            return Fail("Overlap hit on the LeftRightCube named no target mesh_part. Overlap results carry no shape index (FOverlapResult has no such field), so the part cannot be resolved - this is the known gap this test exists to track.")
                if (not SawLeftRightCubeHit?) then return Fail("FindOverlapHits returned no hits against the LeftRightCube ground")
                if (not FoundLeft?) then return Fail("Expected the overlap hit to name the Left mesh_part but it did not")
                if (FoundRight?) then return Fail("Right mesh_part should not be named by the overlap hit - the sphere is over the Left half only")
                return Succeed()
            return Fail("Failed to find simulation entity")
            #>

        # UE-386238 shared scene: ground, one dynamic sphere per entry in SphereLefts, and a volume
        # encompassing them. Spheres are 100cm across, so a landed one centres at Up 100 (the ground's
        # top face is Up 50) and the volume spans Up 60..160 - overlapping a landed sphere, clear of
        # the ground, and clear of the Up 300 spawn height so a hit can only follow a real fall. The
        # volume's collision is cleared so nothing is blocked on the way down; has_collision leaves
        # the per-shape query flag alone, so it still serves as the query source.
        # Returned as (Spheres, Ground, Volume).
        @experimental
        SpawnDynamicSpheresUnderVolume<epic_internal>(SphereLefts:[]float, VolumeLeft:float, VolumeLeftScale:float):?tuple([]test_physics_sphere_mesh_component, test_physics_cube_mesh_component, test_physics_cube_mesh_component) =
            var Ret:?tuple([]test_physics_sphere_mesh_component, test_physics_cube_mesh_component, test_physics_cube_mesh_component) = false
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                Ground := Init_Ground(Sim, ?Translation:=LocationOffset)
                Ground.Body.SetCollidable(true)
                var Spheres:[]test_physics_sphere_mesh_component = array{}
                for (Left : SphereLefts):
                    Sphere := Init_Sphere(Sim, vector3{Left:=Left, Up:=DynamicSphereDropUp, Forward:=0.0} + LocationOffset)
                    Sphere.Body.SetCollidable(true)
                    Sphere.Body.SetDynamic(true)
                    set Spheres += array{Sphere}
                Volume := Init_Ground(Sim, ?Translation:=vector3{Left:=VolumeLeft, Up:=110.0, Forward:=0.0} + LocationOffset, ?Scale:=vector3{Left:=VolumeLeftScale, Up:=1.0, Forward:=3.0})
                Volume.Body.SetCollidable(false)
                set Ret = option{(Spheres, Ground, Volume)}
            return Ret

        # How many of Spheres have fallen below their spawn height. The fall is the evidence the
        # mesh_parts really went dynamic; a sphere that never moved would still sit inside the volume.
        # The spawn height includes LocationOffset, which physics_test_component sets in live sessions.
        @experimental
        CountFallenSpheres<epic_internal>(Spheres:[]test_physics_sphere_mesh_component):int =
            var Fallen:int = 0
            for (Sphere : Spheres):
                if (Sphere.Entity.GetLocalTransform().Translation.Up < DynamicSphereDropUp + LocationOffset.Up):
                    set Fallen += 1
            Fallen

        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        CountOverlapHits<epic_internal>(Volume:test_physics_cube_mesh_component):int =
            var Hits:int = 0
            for (Hit : Volume.Entity.FindOverlapHits()):
                set Hits += 1
            Hits

        # Hits whose TargetMeshHandle names Part. mesh_part is <unique>, so this is identity, not a type test.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        CountOverlapHitsNamingPart<epic_internal>(Volume:test_physics_cube_mesh_component, Part:mesh_part):int =
            var Hits:int = 0
            for (Hit : Volume.Entity.FindOverlapHits()):
                if:
                    TargetPart := Hit.TargetMeshHandle.GetMeshPart[]
                    TargetPart = Part
                then:
                    set Hits += 1
            Hits

        # Hits that named no mesh_part. Every hit in these scenes should name one, so a non-zero count
        # means the part stopped resolving rather than the hit going missing.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        CountOverlapHitsWithNoPart<epic_internal>(Volume:test_physics_cube_mesh_component):int =
            var Hits:int = 0
            for (Hit : Volume.Entity.FindOverlapHits()):
                if (Hit.TargetMeshHandle.GetMeshPart[]):
                    set Hits += 0
                else:
                    set Hits += 1
            Hits

        # UE-386238: one dynamic mesh_part in the volume gives exactly one hit, naming that part. This
        # is the other half of the split Test_TargetMeshPart_UnsetForOverlapQuery pins - overlap results
        # carry no shape index, so only a part claiming the WHOLE body can be named, which the
        # LeftRightCube halves do not and test_physics_sphere_part does.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_FindOverlapHits_DynamicMeshPart_Single<epic_internal><native_callable>()<suspends>:test_physics_result =
            Ret := SpawnDynamicSpheresUnderVolume(array{0.0}, 0.0, 3.0)
            if:
                RetVals := Ret?
                Sphere := RetVals(0)[0]
            then:
                Volume := RetVals(2)
                Sleep(DynamicSphereSettleSeconds)
                Fallen := CountFallenSpheres(RetVals(0))
                if (Fallen <> 1):
                    return Fail("Sphere never fell; SetDynamic did not take effect")
                TotalHits := CountOverlapHits(Volume)
                SphereHits := CountOverlapHitsNamingPart(Volume, Sphere.Body)
                PartlessHits := CountOverlapHitsWithNoPart(Volume)
                if (SphereHits <> 1):
                    return Fail("Expected exactly one hit naming the dynamic mesh_part, got {SphereHits} (total {TotalHits}, {PartlessHits} named no part)")
                if (PartlessHits <> 0):
                    return Fail("{PartlessHits} of {TotalHits} hit(s) named no mesh_part")
                return Succeed(?AdditionalInfo := "{TotalHits} hit(s); {SphereHits} named the dynamic mesh_part; {PartlessHits} partless")
            return Fail("Failed to SpawnDynamicSpheresUnderVolume")

        # UE-386238: two dynamic mesh_parts give a hit per part, each naming its own. Together with the
        # single-part case this separates "a hit per mesh_part" from "a hit per entity", which one
        # target cannot distinguish.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_FindOverlapHits_DynamicMeshParts_Multiple<epic_internal><native_callable>()<suspends>:test_physics_result =
            Ret := SpawnDynamicSpheresUnderVolume(array{0.0, DynamicSphereRowPitch}, DynamicSphereRowPitch / 2.0, 4.0)
            if:
                RetVals := Ret?
                SphereA := RetVals(0)[0]
                SphereB := RetVals(0)[1]
            then:
                Volume := RetVals(2)
                Sleep(DynamicSphereSettleSeconds)
                Fallen := CountFallenSpheres(RetVals(0))
                if (Fallen <> 2):
                    return Fail("Both spheres should have fallen; SetDynamic did not take effect")
                TotalHits := CountOverlapHits(Volume)
                HitsA := CountOverlapHitsNamingPart(Volume, SphereA.Body)
                HitsB := CountOverlapHitsNamingPart(Volume, SphereB.Body)
                PartlessHits := CountOverlapHitsWithNoPart(Volume)
                if (TotalHits <> 2):
                    return Fail("Expected exactly two hits, one per dynamic mesh_part, got {TotalHits} ({PartlessHits} named no part)")
                if (HitsA <> 1):
                    return Fail("Expected one hit naming sphere A's mesh_part, got {HitsA}")
                if (HitsB <> 1):
                    return Fail("Expected one hit naming sphere B's mesh_part, got {HitsB}")
                return Succeed(?AdditionalInfo := "{TotalHits} hit(s); A={HitsA} B={HitsB}; {PartlessHits} partless")
            return Fail("Failed to SpawnDynamicSpheresUnderVolume")

        # UE-386238: removing one of the two dynamic mesh_parts leaves a hit for the remaining part and
        # nothing more. A mesh_part is a field on its mesh_component, so removing the component removes
        # the part; the entity stays in the simulation, so a hit still naming it would be a stale body.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_FindOverlapHits_DynamicMeshPart_AfterRemoval<epic_internal><native_callable>()<suspends>:test_physics_result =
            Ret := SpawnDynamicSpheresUnderVolume(array{0.0, DynamicSphereRowPitch}, DynamicSphereRowPitch / 2.0, 4.0)
            if:
                RetVals := Ret?
                SphereA := RetVals(0)[0]
                SphereB := RetVals(0)[1]
            then:
                Volume := RetVals(2)
                Sleep(DynamicSphereSettleSeconds)
                Fallen := CountFallenSpheres(RetVals(0))
                if (Fallen <> 2):
                    return Fail("Both spheres should have fallen; SetDynamic did not take effect")

                # Baseline first, or a query that silently stopped working would look like a clean removal.
                BeforeTotal := CountOverlapHits(Volume)
                if (BeforeTotal <> 2):
                    return Fail("Expected two hits before the removal, got {BeforeTotal}")

                SphereAEntity:entity = SphereA.Entity
                SphereA.RemoveFromEntity()
                # Let the removal reach the physics scene before querying it again.
                Sleep(0.1)
                if (SphereAEntity.GetComponent[test_physics_sphere_mesh_component]):
                    return Fail("Sphere A mesh_component should be gone after RemoveFromEntity")

                AfterTotal := CountOverlapHits(Volume)
                HitsA := CountOverlapHitsNamingPart(Volume, SphereA.Body)
                HitsB := CountOverlapHitsNamingPart(Volume, SphereB.Body)
                PartlessHits := CountOverlapHitsWithNoPart(Volume)
                if (AfterTotal <> 1):
                    return Fail("Expected exactly one hit after the removal, got {AfterTotal} ({PartlessHits} named no part)")
                if (HitsA <> 0):
                    return Fail("The removed mesh_part is still being named: {HitsA} hit(s)")
                if (HitsB <> 1):
                    return Fail("Expected the remaining mesh_part to still be named, got {HitsB}")
                return Succeed(?AdditionalInfo := "after removal: {AfterTotal} hit(s); A={HitsA} B={HitsB}; {PartlessHits} partless")
            return Fail("Failed to SpawnDynamicSpheresUnderVolume")

        # UE-386246 / FNE-TC-53260: has_collision events fire before a mid-session Entity.RemoveFromParent() and never after.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_CollisionEventsStopAfterRemoveFromParent<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Ground: a collidable cube. collision_event_counter_component subscribes to its Begin/Collided/End
                # has_collision events (never cancelled), and remove_from_parent_after_delay_component calls
                # RemoveFromParent() on it mid-session, after CollisionRemovalDelaySeconds.
                Ground := Init_Ground(Sim, ?Translation:=LocationOffset)
                Ground.Body.SetCollidable(true)
                GroundEntity:entity = Ground.Entity
                Counter := collision_event_counter_component{Entity := GroundEntity}
                GroundEntity.AddComponents(array{Counter, remove_from_parent_after_delay_component{Entity := GroundEntity, DelaySeconds := CollisionRemovalDelaySeconds}})
                if (Counter.Subscriptions.Length <> 3):
                    return Fail("Expected 3 has_collision subscriptions, got {Counter.Subscriptions.Length}")
                set TestEventListeners += Counter.Subscriptions

                # Sphere: initialized above the ground, made dynamic on BeginSimulation, and dropped 50cm onto the
                # ground's top face (Up 50), firing Begin/Collided. Once the ground is removed there is nothing
                # under it, so it falls; FellCond below checks it drops past Up -100.
                Sphere := Init_Sphere(Sim, vector3{Up:=150.0} + LocationOffset)
                Sphere.Entity.AddComponents(array{set_dynamic_on_begin_simulation_component{Entity := Sphere.Entity}})
                if (not Sphere.Body.GetDynamic()?):
                    return Fail("Sphere mesh_part was not made dynamic on BeginSimulation")

                RemovedCond := cond_removed_from_parent_timeout:
                    Target := GroundEntity
                    Timeout := CollisionRemovalDelaySeconds + 5.0
                bRemoved:logic = RemovedCond.Await()
                if (not bRemoved?):
                    return Fail("Entity.RemoveFromParent() never took effect")
                if (Counter.EndSimulationCount <> 1):
                    return Fail("Expected exactly one OnEndSimulation on removal, got {Counter.EndSimulationCount}")
                if (Counter.BeginCollision.CountAtEndSimulation = 0 or Counter.Collided.CountAtEndSimulation = 0):
                    return Fail("Collision events never fired before removal: {Counter.Summary()}")
                if (GroundEntity.GetSimulationEntity[]):
                    return Fail("Removed entity is still under the simulation entity")

                FellCond := cond_comparison_timeout(entity, float):
                    Timeout := 3.0
                    Data := Sphere.Entity
                    GetA := EntityGetTransformUpAxis
                    ABComparison := ABComparisonLtFloat
                    B := LocationOffset.Up - 100.0
                bFell:logic = FellCond.Await()
                if (not bFell?):
                    return Fail("Sphere did not fall through the removed entity; its body is still in the physics scene")

                if (Counter.EventsAfterEndSimulation() <> 0):
                    return Fail("Collision events delivered after removal: {Counter.Summary()}")
                return Succeed(?AdditionalInfo := Counter.Summary())
            return Fail("Failed to find simulation entity")

        @experimental
        Test_FindSweepHits_MeshParts<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # LeftRightCube spans Left=-50..+50 at scale 100, split at Left=0.
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                # Place sphere clear of the cube at Left=+200 and sweep towards origin so the
                # leading edge contacts the +Left side (the Left mesh_part) first.
                StartPos:vector3 = vector3{Left:=200.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                Sleep(0.1)
                Displacement:vector3 = vector3{Left:=-200.0, Up:=0.0, Forward:=0.0}
                var Hits:[]sweep_hit = array{}
                for (Hit : SphereMesh.Entity.FindSweepHits(Displacement)):
                    set Hits += array{Hit}
                if (Hits.Length = 0) then return Fail("Expected at least one sweep hit against the LeftRightCube ground")
                # Hits are sorted by distance, so Hits[0] is the leading-edge contact (Left mesh_part).
                if:
                    First := Hits[0]
                then:
                    var TargetIsCube:logic = false
                    if:
                        TargetComponent := First.TargetMeshHandle.GetComponent[]
                        TargetComponent = LeftRightCube
                    then:
                        set TargetIsCube = true
                    if (not TargetIsCube?) then return Fail("First sweep hit's TargetMeshHandle did not name LeftRightCube")
                    # The hit mesh_part is on TargetMeshHandle, not collision_element.
                    if:
                        TargetPart := First.TargetMeshHandle.GetMeshPart[]
                    then:
                        var FoundLeft:logic = false
                        var FoundRight:logic = false
                        if:
                            LeftPart := left_cube_mesh_part[TargetPart]
                        then:
                            set FoundLeft = true
                        if:
                            RightPart := right_cube_mesh_part[TargetPart]
                        then:
                            set FoundRight = true
                        if (not FoundLeft?) then return Fail("First sweep hit should resolve to the Left mesh_part")
                        if (FoundRight?) then return Fail("First sweep hit should not resolve to the Right mesh_part - sphere contacted +Left side first")
                    else:
                        return Fail("First sweep hit's TargetMeshHandle has no mesh_part; expected the Left mesh_part")
                else:
                    return Fail("Hits[0] was unexpectedly empty")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # UE-386237: two cubes set dynamic via a mesh_part's has_dynamics fall into a row on the sweep
        # line. Their shapes block, so a sweep crossing both reports only the nearer one, then the far
        # one once removed.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_FindSweepHits_DynamicMeshParts<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The sweep runs along -Left, so NearCube is crossed first.
                DropHeight:float = 200.0

                GroundMesh := Init_Ground(Sim, ?Translation:=LocationOffset)
                GroundMesh.Body.SetCollidable(true)

                NearCube := Init_DynamicCube(Sim, vector3{Left:=150.0, Up:=DropHeight, Forward:=0.0} + LocationOffset)
                FarCube := Init_DynamicCube(Sim, vector3{Left:=-150.0, Up:=DropHeight, Forward:=0.0} + LocationOffset)

                # Hand both mesh_parts to physics through has_dynamics
                NearCube.Body.SetCollidable(true)
                FarCube.Body.SetCollidable(true)
                NearCube.Body.SetDynamic(true)
                FarCube.Body.SetDynamic(true)

                if (NearCube.Body.GetDynamic() = false) then return Fail("SetDynamic(true) on the near mesh_part did not take")
                if (FarCube.Body.GetDynamic() = false) then return Fail("SetDynamic(true) on the far mesh_part did not take")

                # Both must settle before the sweep, or the hit set depends on when it happens to run
                NearAtRest:logic = AwaitDynamicRest(NearCube.Body, 15.0)
                if (not NearAtRest?) then return Fail("The near dynamic cube never came to rest, it is at {NearCube.Entity.GetLocalTransform().Translation}")

                FarAtRest:logic = AwaitDynamicRest(FarCube.Body, 15.0)
                if (not FarAtRest?) then return Fail("The far dynamic cube never came to rest, it is at {FarCube.Entity.GetLocalTransform().Translation}")

                # Having fallen is what proves SetDynamic reached the body rather than just setting a flag
                NearSettled:vector3 = NearCube.Entity.GetLocalTransform().Translation
                FarSettled:vector3 = FarCube.Entity.GetLocalTransform().Translation

                if (NearSettled.Up >= DropHeight + LocationOffset.Up) then return Fail("The near cube never fell; SetDynamic did not hand its mesh_part to physics")
                if (FarSettled.Up >= DropHeight + LocationOffset.Up) then return Fail("The far cube never fell; SetDynamic did not hand its mesh_part to physics")

                # Kept small so it clears the ground and cannot block on that instead of a target.
                SweeperScale:vector3 = vector3{Left:=0.2, Up:=0.2, Forward:=0.2}
                SweeperStart:vector3 = vector3{Left:=NearSettled.Left + 300.0, Up:=NearSettled.Up, Forward:=LocationOffset.Forward}

                Sweeper := Init_Ground(Sim, ?Translation:=SweeperStart, ?Scale:=SweeperScale)
                Sweeper.Body.SetCollidable(true)
                Sleep(0.1)

                # The near cube blocks, so the far one must not be reported behind it
                Displacement:vector3 = vector3{Left:=-800.0, Up:=0.0, Forward:=0.0}

                Blocked := CheckSweep(Sweeper.Entity, Displacement, NearCube, FarCube, "Sweeping across both cubes")
                if (not Blocked.Success?) then return Blocked

                # With the blocker gone the same sweep must now reach the far cube
                NearCube.Entity.RemoveFromParent()

                RemovalCond := cond_sweep_misses_timeout:
                    Sweeper := Sweeper.Entity
                    Displacement := Displacement
                    Target := NearCube
                    Timeout := 2.0
                    Timestep := 0.1
                RemovalReached:logic = RemovalCond.Await()
                if (not RemovalReached?) then return Fail("The sweep still reports the near cube 2 seconds after it was removed")

                Remaining := CheckSweep(Sweeper.Entity, Displacement, FarCube, NearCube, "After removing the near cube")
                if (not Remaining.Success?) then return Remaining

                return Succeed(?AdditionalInfo := "Blocked on the near cube ({Blocked.What} hit(s)), then hit the far cube once removed ({Remaining.What} hit(s))")
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # mesh_part_handle source/target mesh_part rules
        #
        # The source mesh_part is only meaningful when a hit is result data for a mesh_part
        # has_collision callback. Queries whose geometry is a whole mesh_component, and
        # mesh_component-level callbacks, have no single source part and must leave it unset.
        # ----------------------------------------------------------------------

        # A sweep issued from a mesh_component must not name a source mesh_part.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_SourceMeshPart_UnsetForComponentQuery<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                StartPos:vector3 = vector3{Left:=200.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                Sleep(0.1)
                Displacement:vector3 = vector3{Left:=-200.0, Up:=0.0, Forward:=0.0}
                var Checked:int = 0
                for (Hit : SphereMesh.Entity.FindSweepHits(Displacement)):
                    set Checked += 1
                    if (Hit.SourceMeshHandle.GetMeshPart[]):
                        return Fail("A sweep issued from a mesh_component reported a source mesh_part; it must be unset")
                    if:
                        SourceComp := Hit.SourceMeshHandle.GetComponent[]
                    then:
                        if (SourceComp <> SphereMesh) then return Fail("SourceMeshHandle.GetComponent() should be the querying sphere")
                    else:
                        return Fail("SourceMeshHandle.GetComponent() failed; expected the querying sphere")
                if (Checked = 0) then return Fail("Expected at least one sweep hit against the LeftRightCube ground")
                return Succeed(?AdditionalInfo := "Checked {Checked} sweep hit(s)")
            return Fail("Failed to find simulation entity")

        # Overlaps delivered through a mesh_part's own has_collision event must name that part.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_SourceMeshPart_SetForMeshPartOverlapEvent<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                LeftHalfPos:vector3 = vector3{Left:=60.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, LeftHalfPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                set OverlapHistory = array{}
                set TestEventListeners += array{ LeftRightCube.Left.GetBeginOverlapEvent().Subscribe(Test_Overlap_Entered) }
                Sleep(0.5)
                if (OverlapHistory.Length = 0) then return Fail("Expected at least one OverlapEntered event on the Left mesh_part")
                if:
                    First := OverlapHistory[0]
                then:
                    if:
                        SourcePart := First.Hit.SourceMeshHandle.GetMeshPart[]
                    then:
                        var IsLeft:logic = false
                        if:
                            LeftPart := left_cube_mesh_part[SourcePart]
                        then:
                            set IsLeft = true
                        if (not IsLeft?) then return Fail("Source mesh_part should be the Left mesh_part the event was subscribed on")
                    else:
                        return Fail("A mesh_part overlap event reported no source mesh_part; it must name the subscribed part")
                else:
                    return Fail("OverlapHistory[0] was unexpectedly empty")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Collisions delivered through a mesh_part's own has_collision event must name that part.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_SourceMeshPart_SetForMeshPartCollisionEvent<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                # Drop a dynamic sphere onto the +Left half so it collides with the Left mesh_part.
                DropPos:vector3 = vector3{Left:=60.0, Up:=150.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, DropPos)
                SphereMesh.Body.SetCollidable(true)
                set HitsHistoryEnteredExited = array{}
                set TestEventListeners += array{ LeftRightCube.Left.GetBeginCollisionEvent().Subscribe(Test_CollisionEvents_CollisionEntered) }
                SphereMesh.Body.SetDynamic(true)
                Sleep(2.0)
                if (HitsHistoryEnteredExited.Length = 0) then return Fail("Expected a CollisionEntered event on the Left mesh_part")
                if:
                    First := HitsHistoryEnteredExited[0]
                then:
                    if:
                        SourcePart := First.Hit.SourceMeshHandle.GetMeshPart[]
                    then:
                        var IsLeft:logic = false
                        if:
                            LeftPart := left_cube_mesh_part[SourcePart]
                        then:
                            set IsLeft = true
                        if (not IsLeft?) then return Fail("Collision source mesh_part should be the Left mesh_part the event was subscribed on")
                    else:
                        return Fail("A mesh_part collision event reported no source mesh_part; it must name the subscribed part")
                else:
                    return Fail("HitsHistoryEnteredExited[0] was unexpectedly empty")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # mesh_component-level collision events cover the whole mesh, so they must not name a part.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                DropPos:vector3 = vector3{Left:=60.0, Up:=150.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, DropPos)
                SphereMesh.Body.SetCollidable(true)
                set HitsHistoryEnteredExited = array{}
                set TestEventListeners += array{ LeftRightCube.CollisionEnteredEvent.Subscribe(Test_CollisionEvents_CollisionEntered) }
                SphereMesh.Body.SetDynamic(true)
                Sleep(2.0)
                if (HitsHistoryEnteredExited.Length = 0) then return Fail("Expected a CollisionEntered event on the mesh_component")
                for (Entry : HitsHistoryEnteredExited):
                    if (Entry.Hit.SourceMeshHandle.GetMeshPart[]):
                        return Fail("A mesh_component collision event reported a source mesh_part; it must be unset")
                return Succeed(?AdditionalInfo := "Checked {HitsHistoryEnteredExited.Length} collision event(s)")
            return Fail("Failed to find simulation entity")

        # UE-382969: a contact with an actor that fronts no entity still reports a collision_hit, with a
        # target handle that names nothing. The spec spawns two static mesh cubes at LocationOffset and
        # LocationOffset + Left 160, so a sphere dropped between them wedges against both: two enters, on the
        # mesh_part and the mesh_component event paths, and two exits once it is teleported away. Two
        # actors with identical handles must still be tracked apart.
        # The mesh_part path is counted per callback: each is one (target, part) transition, and its hit
        # count is one per contact point, which exceeds one when a dispatch merges physics steps. The
        # mesh_component path signals one hit per far object per frame, so it is counted per hit.
        var ActorTarget_PartBegins<private>:int = 0
        var ActorTarget_PartEnds<private>:int = 0
        var ActorTarget_ComponentBeginHits<private>:int = 0
        var ActorTarget_ComponentEndHits<private>:int = 0
        var ActorTarget_Failure<private>:string = ""
        @experimental
        ActorTarget_CheckHit<private>(Hit:collision_hit, ExpectContacts:logic):void =
            if (not Hit.SourceMeshHandle.GetEntity[]) then set ActorTarget_Failure = "A hit's source handle named no entity"
            if (Hit.TargetMeshHandle.GetEntity[]) then set ActorTarget_Failure = "An actor hit's target handle named an entity"
            if (Hit.TargetMeshHandle.GetComponent[]) then set ActorTarget_Failure = "An actor hit's target handle named a mesh_component"
            if (Hit.TargetMeshHandle.GetMeshPart[]) then set ActorTarget_Failure = "An actor hit's target handle named a mesh_part"
            if (ExpectContacts? and Hit.ContactPoints.Length = 0) then set ActorTarget_Failure = "An enter hit had no contact points"
        @experimental
        ActorTarget_OnPartBegin<private>(Hits:generator(collision_hit)):void =
            set ActorTarget_PartBegins += 1
            for (Hit : Hits):
                ActorTarget_CheckHit(Hit, true)
        @experimental
        ActorTarget_OnPartEnd<private>(Hits:generator(collision_hit)):void =
            set ActorTarget_PartEnds += 1
            for (Hit : Hits):
                ActorTarget_CheckHit(Hit, false)
        @experimental
        ActorTarget_OnComponentBegin<private>(Hits:generator(collision_hit)):void =
            for (Hit : Hits):
                set ActorTarget_ComponentBeginHits += 1
                ActorTarget_CheckHit(Hit, true)
        @experimental
        ActorTarget_OnComponentEnd<private>(Hits:generator(collision_hit)):void =
            for (Hit : Hits):
                set ActorTarget_ComponentEndHits += 1
                ActorTarget_CheckHit(Hit, false)
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_CollisionEvents_ActorTarget<epic_internal>()<suspends>:test_physics_result =
            set ActorTarget_PartBegins = 0
            set ActorTarget_PartEnds = 0
            set ActorTarget_ComponentBeginHits = 0
            set ActorTarget_ComponentEndHits = 0
            set ActorTarget_Failure = ""
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # The cubes' facing sides are at Left 50 and Left 110; the sphere (radius 50) cannot fall through.
                SphereMesh := Init_Sphere(Sim, vector3{Left:=80.0, Up:=120.0} + LocationOffset)
                # has_collision reports an exit when its body sleeps, which a resting sphere soon would.
                SphereMesh.Body.SetSleepType(ue_phys_sleep_type.NeverSleep)
                set TestEventListeners += array{ SphereMesh.Body.GetBeginCollisionEvent().Subscribe(ActorTarget_OnPartBegin) }
                set TestEventListeners += array{ SphereMesh.Body.GetEndCollisionEvent().Subscribe(ActorTarget_OnPartEnd) }
                set TestEventListeners += array{ SphereMesh.CollisionEnteredEvent.Subscribe(ActorTarget_OnComponentBegin) }
                set TestEventListeners += array{ SphereMesh.CollisionExitedEvent.Subscribe(ActorTarget_OnComponentEnd) }
                SphereMesh.Body.SetDynamic(true)
                block:
                    if (SphereMeshDyn := has_dynamics[SphereMesh.Body]):
                        Cond := cond_rest_timeout:
                            Dyn := SphereMeshDyn
                            Timeout := 5.0
                        AtRest:logic = Cond.Await()
                        if (not AtRest?) then return Fail("The sphere never came to rest between the cubes")
                    else:
                        return Fail("SphereMesh.Body not has_dynamics.")
                if (ActorTarget_Failure <> "") then return Fail(ActorTarget_Failure)
                # Bounces add enter/exit pairs, so the live contact count is compared rather than the totals.
                if (ActorTarget_PartBegins - ActorTarget_PartEnds <> 2) then return Fail("Expected the mesh_part to be touching both cubes, got {ActorTarget_PartBegins} enters and {ActorTarget_PartEnds} exits")
                if (ActorTarget_ComponentBeginHits - ActorTarget_ComponentEndHits <> 2) then return Fail("Expected the mesh_component to be touching both cubes, got {ActorTarget_ComponentBeginHits} enters and {ActorTarget_ComponentEndHits} exits")
                SphereMesh.Entity.SetLocalTransform(transform{Translation := vector3{Left:=100000.0, Up:=100000.0, Forward:=100000.0} + LocationOffset})
                Sleep(0.5)
                if (ActorTarget_Failure <> "") then return Fail(ActorTarget_Failure)
                if (ActorTarget_PartEnds <> ActorTarget_PartBegins) then return Fail("Expected a mesh_part exit per enter after the teleport, got {ActorTarget_PartBegins} enters and {ActorTarget_PartEnds} exits")
                if (ActorTarget_ComponentEndHits <> ActorTarget_ComponentBeginHits) then return Fail("Expected a mesh_component exit per enter after the teleport, got {ActorTarget_ComponentBeginHits} enters and {ActorTarget_ComponentEndHits} exits")
                return Succeed(?AdditionalInfo := "mesh_part {ActorTarget_PartBegins} enters / {ActorTarget_PartEnds} exits, mesh_component {ActorTarget_ComponentBeginHits} enters / {ActorTarget_ComponentEndHits} exits")
            return Fail("Failed to find simulation entity")

        # A mesh_component-level collision exit must name the same target mesh_part its enter named.
        # Enters fan out per target mesh_part, so the transitions behind them are tracked per
        # (mesh_component, mesh_part) as well: tracking only the component would report a single
        # part-less exit for what were several per-part enters, and would miss the enter entirely when
        # a second mesh_part of an already-touching component came into contact.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_TargetMeshPart_CollisionExitIsPerPart<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                # Drop a dynamic sphere onto the +Left half. Subscribing on the sphere's
                # mesh_component puts the cube on the target side, so the target part is Left/Right.
                DropPos:vector3 = vector3{Left:=60.0, Up:=150.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, DropPos)
                SphereMesh.Body.SetCollidable(true)
                set HitsHistoryEnteredExited = array{}
                set TestEventListeners += array{ SphereMesh.CollisionEnteredEvent.Subscribe(Test_CollisionEvents_CollisionEntered) }
                set TestEventListeners += array{ SphereMesh.CollisionExitedEvent.Subscribe(Test_CollisionEvents_CollisionExited) }
                SphereMesh.Body.SetDynamic(true)
                Sleep(2.0)
                var NumEnteredLeft:int = 0
                for (Entry : HitsHistoryEnteredExited):
                    if (Entry.Type = hit_history_type.CollisionEntered):
                        if:
                            TargetPart := Entry.Hit.TargetMeshHandle.GetMeshPart[]
                            LeftPart := left_cube_mesh_part[TargetPart]
                        then:
                            set NumEnteredLeft += 1
                if (NumEnteredLeft = 0) then return Fail("Expected a CollisionEntered event naming the Left mesh_part the sphere landed on")
                # Launch the sphere clear of the cube. SetLinearVelocity also wakes the body, which
                # matters because a body that fell asleep in contact is deliberately kept in the tracked
                # set rather than reported as an exit.
                SphereMesh.Body.SetLinearVelocity(vector3{Left:=0.0, Up:=1500.0, Forward:=0.0})
                Sleep(2.0)
                var NumExited:int = 0
                var NumExitedLeft:int = 0
                for (Entry : HitsHistoryEnteredExited):
                    if (Entry.Type = hit_history_type.CollisionExited):
                        set NumExited += 1
                        if (Entry.Hit.ContactPoints.Length > 0) then return Fail("A collision exit reported {Entry.Hit.ContactPoints.Length} contact point(s); an exit carries none")
                        if:
                            TargetPart := Entry.Hit.TargetMeshHandle.GetMeshPart[]
                            LeftPart := left_cube_mesh_part[TargetPart]
                        then:
                            set NumExitedLeft += 1
                if (NumExited = 0) then return Fail("Expected a CollisionExited event once the sphere left the cube")
                if (NumExitedLeft <> NumExited) then return Fail("{NumExited - NumExitedLeft} of {NumExited} collision exit(s) did not name the Left mesh_part their enter named")
                return Succeed(?AdditionalInfo := "{NumEnteredLeft} enter(s) and {NumExited} exit(s), all naming the Left mesh_part")
            return Fail("Failed to find simulation entity")

        # TODO: this documents a known gap, not desired behavior. FOverlapResult carries no shape index
        # (see the TODO in CollisionQuery.cpp's ResolveTargetMeshParts), so shape claims cannot be matched
        # and only parts claiming the whole body can be named. LeftRightCube's halves claim one shape each
        # and no body, so the target part is unset. Once overlaps report the shape, replace this with a
        # test asserting the overlapped half is named, matching Test_FindSweepHits_MeshParts.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_TargetMeshPart_UnsetForOverlapQuery<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                SpherePos:vector3 = vector3{Left:=60.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, SpherePos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                Sleep(0.1)
                var CubeHits:int = 0
                for (Hit : SphereMesh.Entity.FindOverlapHits()):
                    if:
                        TargetComponent := Hit.TargetMeshHandle.GetComponent[]
                        TargetComponent = LeftRightCube
                    then:
                        set CubeHits += 1
                        if (Hit.TargetMeshHandle.GetMeshPart[]):
                            return Fail("An overlap hit named a target mesh_part. While overlaps report no shape index, only a part claiming the whole body may be named - and neither half of the LeftRightCube claims one, they claim shapes. If overlaps have since started reporting the shape, this test is what needs updating, not the converter.")
                if (CubeHits = 0) then return Fail("FindOverlapHits returned no hits against the LeftRightCube ground")
                return Succeed(?AdditionalInfo := "Checked {CubeHits} overlap hit(s) against the LeftRightCube")
            return Fail("Failed to find simulation entity")

        # A query touching several target mesh_parts must give a hit per part, each naming its own.
        # Sweeps report the shape hit, so sweeping across the cube crosses both halves and both resolve.
        #
        # NOTE: this covers several parts across one query. The narrower case - one query *result*
        # resolving to more than one part - needs two parts with overlapping shape claims, which no
        # current test asset declares, so the per-result fan-out is not yet exercised with >1 part.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_TargetMeshParts_MultipleHits<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # LeftRightCube spans Left=-50..+50 at scale 100, split at Left=0.
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                StartPos:vector3 = vector3{Left:=200.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                Sleep(0.1)
                # Sweep clear across the cube so the sphere passes over the +Left half and then the -Left half.
                Displacement:vector3 = vector3{Left:=-400.0, Up:=0.0, Forward:=0.0}
                var CubeHits:int = 0
                var FoundLeft:logic = false
                var FoundRight:logic = false
                for (Hit : SphereMesh.Entity.FindSweepHits(Displacement)):
                    if:
                        TargetComponent := Hit.TargetMeshHandle.GetComponent[]
                        TargetComponent = LeftRightCube
                    then:
                        set CubeHits += 1
                        if:
                            TargetPart := Hit.TargetMeshHandle.GetMeshPart[]
                        then:
                            if:
                                LeftPart := left_cube_mesh_part[TargetPart]
                            then:
                                set FoundLeft = true
                            if:
                                RightPart := right_cube_mesh_part[TargetPart]
                            then:
                                set FoundRight = true
                        else:
                            return Fail("A sweep hit against the LeftRightCube named no target mesh_part; sweeps report a shape index so the part should resolve")
                if (CubeHits < 2) then return Fail("Expected at least two sweep hits against the LeftRightCube, one per mesh_part crossed, got {CubeHits}")
                if (not FoundLeft?) then return Fail("Expected a sweep hit naming the Left mesh_part")
                if (not FoundRight?) then return Fail("Expected a sweep hit naming the Right mesh_part")
                return Succeed(?AdditionalInfo := "{CubeHits} sweep hit(s) against the cube, naming both Left and Right")
            return Fail("Failed to find simulation entity")

        # ----------------------------------------------------------------------
        # has_ue_physics_properties
        # ----------------------------------------------------------------------

        @experimental
        Test_Gravity<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                StartingPos:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartingPos)
                # Run
                if (SphereMesh.Body.GetGravityEnabled() = false) then return Fail("Gravity should be true by default")
                SphereMesh.Body.SetGravityEnabled(false)
                if (SphereMesh.Body.GetGravityEnabled() = true) then return Fail("SphereMesh.Body.SetGravityEnabled(false) didn't set gravity to false")
                SphereMesh.Body.SetDynamic(true)
                Sleep(0.1) 
                if (SphereMesh.Entity.GetLocalTransform().Translation.Up < StartingPos.Up) then return Fail("Sphere fell even though gravity was disabled")
                SphereMesh.Body.SetGravityEnabled(true)
                if (SphereMesh.Body.GetGravityEnabled() = false) then return Fail("SphereMesh.Body.SetGravityEnabled(true) didn't set gravity to true")
                Sleep(0.1) 
                if (SphereMesh.Entity.GetLocalTransform().Translation.Up >= StartingPos.Up) then return Fail("Sphere isn't falling even though gravity was enabled")
                PreHeight:float = SphereMesh.Entity.GetLocalTransform().Translation.Up
                SphereMesh.Body.SetGravityEnabled(false)
                SphereMesh.Body.SetLinearVelocity(vector3{Left:=0.0,Up:=0.0,Forward:=0.0})
                Sleep(0.1) 
                PostHeight:float = SphereMesh.Entity.GetLocalTransform().Translation.Up
                if (PostHeight < PreHeight) then return Fail("Sphere continued falling even after gravity was disabled. Was at height {PreHeight}, now {PostHeight}")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Note: Cannot be run through physics_test_visualizer_component. Setting the value of gravity on a gravity group is still C++ only. The C++ spec points gravity group 1 along engine +Y, which is -Left.
        @experimental
        Test_GravityGroupIndex<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                StartingPos:vector3 = vector3{Left:=0.0,Up:=0.0,Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartingPos)
                # Run
                SphereMesh.Body.SetGravityGroupIndex(1);
                if (SphereMesh.Body.GetGravityGroupIndex() <> 1) then return Fail("Gravity group wasn't set to 1")
                SphereMesh.Body.SetDynamic(true)
                PreLeft:float = StartingPos.Left
                Sleep(0.4);
                PostLeft:float = SphereMesh.Entity.GetLocalTransform().Translation.Left
                if (Abs(PostLeft - PreLeft) < GravityGroupMinSideDistance) then return Fail("Sphere did not travel side to side. Was at {PreLeft}, now {PostLeft}. Expected a move of at least {GravityGroupMinSideDistance}")
                return Succeed(?AdditionalInfo := "Left went from {PreLeft} to {PostLeft}")
            return Fail("Failed to find simulation entity")

        # Handle tests: construction and accessors only; access-denied paths can't be authored yet.
        @available{MinUploadedAtFNVersion := 4300}
        Test_Handles_EntityHandle<epic_internal><native_callable>()<suspends>:test_physics_result =
            Handle:entity_handle = entity_handle{Entity := option{Entity}}
            if (Got := Handle.GetEntity[]):
                if (Got <> Entity) then return Fail("entity_handle.GetEntity returned a different entity")
            else:
                return Fail("entity_handle.GetEntity failed for a handle built with an entity")
            Empty:entity_handle = entity_handle{}
            if (Empty.GetEntity[]) then return Fail("entity_handle.GetEntity succeeded for a handle with no entity")
            return Succeed()

        @experimental
        @available{MinUploadedAtFNVersion := 4400}
        Test_Handles_MakeEntityHandle<epic_internal><native_callable>()<suspends>:test_physics_result =
            Handle:entity_handle = MakeEntityHandle(Entity)
            if (Got := Handle.GetEntity[]):
                if (Got <> Entity) then return Fail("MakeEntityHandle built a handle that returned a different entity")
            else:
                return Fail("entity_handle.GetEntity failed for a handle built by MakeEntityHandle")
            return Succeed()

        @available{MinUploadedAtFNVersion := 4300}
        Test_Handles_ComponentHandle<epic_internal><native_callable>()<suspends>:test_physics_result =
            Handle:component_handle(test_physics_component) = component_handle(test_physics_component){Entity := option{Entity}, Component := option{Self}}
            if (Got := Handle.GetComponent[]):
                # Typed as t, so no cast is needed.
                if (Got <> Self) then return Fail("component_handle.GetComponent returned a different component")
                if (Got.LocationOffset <> LocationOffset) then return Fail("component_handle.GetComponent's result did not read as a test_physics_component")
            else:
                return Fail("component_handle.GetComponent failed for a handle built with a component")
            if (not (Handle.GetEntity[] = Entity)) then return Fail("component_handle.GetEntity (inherited) did not return the handle's entity")
            AsEntityHandle:entity_handle = Handle
            if (not (AsEntityHandle.GetEntity[] = Entity)) then return Fail("A component_handle used as an entity_handle did not return its entity")
            Generic:component_handle(component) = component_handle(component){Entity := option{Entity}, Component := option{Self}}
            if (not (Generic.GetComponent[] = Self)) then return Fail("component_handle(component).GetComponent did not return the handle's component")
            NoComponent:component_handle(test_physics_component) = component_handle(test_physics_component){Entity := option{Entity}}
            if (NoComponent.GetComponent[]) then return Fail("component_handle.GetComponent succeeded for a handle with no component")
            if (not (NoComponent.GetEntity[] = Entity)) then return Fail("component_handle.GetEntity failed for a handle with an entity but no component")
            return Succeed()

        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_Handles_MeshPartHandle<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                SphereMesh := Init_Sphere(Sim, LocationOffset)
                Handle:mesh_part_handle = mesh_part_handle{Entity := option{SphereMesh.Entity}, Component := option{SphereMesh}, MeshPart := option{SphereMesh.Body}}
                if (not (Handle.GetEntity[] = SphereMesh.Entity)) then return Fail("mesh_part_handle.GetEntity did not return the sphere's entity")
                if (not (Handle.GetComponent[] = SphereMesh)) then return Fail("mesh_part_handle.GetComponent did not return the sphere's mesh_component")
                if (not (Handle.GetMeshPart[] = SphereMesh.Body)) then return Fail("mesh_part_handle.GetMeshPart did not return the sphere's Body mesh_part")
                AsComponentHandle:component_handle(mesh_component) = Handle
                if (not (AsComponentHandle.GetComponent[] = SphereMesh)) then return Fail("A mesh_part_handle used as a component_handle(mesh_component) did not return its component")
                AsEntityHandle:entity_handle = Handle
                if (not (AsEntityHandle.GetEntity[] = SphereMesh.Entity)) then return Fail("A mesh_part_handle used as an entity_handle did not return its entity")
                NoPart:mesh_part_handle = mesh_part_handle{Entity := option{SphereMesh.Entity}, Component := option{SphereMesh}}
                if (NoPart.GetMeshPart[]) then return Fail("mesh_part_handle.GetMeshPart succeeded for a handle with no mesh_part")
                if (not (NoPart.GetComponent[] = SphereMesh)) then return Fail("mesh_part_handle.GetComponent failed for a handle with no mesh_part")
                Empty:mesh_part_handle = mesh_part_handle{}
                if (Empty.GetEntity[]) then return Fail("mesh_part_handle.GetEntity succeeded for an empty handle")
                if (Empty.GetComponent[]) then return Fail("mesh_part_handle.GetComponent succeeded for an empty handle")
                if (Empty.GetMeshPart[]) then return Fail("mesh_part_handle.GetMeshPart succeeded for an empty handle")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # MakeMeshPartHandle is the native construction path.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_Handles_MakeMeshPartHandle<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                SphereMesh := Init_Sphere(Sim, LocationOffset)
                Data:mesh_part_handle_data = mesh_part_handle_data{Entity := option{SphereMesh.Entity}, MeshComponent := option{SphereMesh}, MeshPart := option{SphereMesh.Body}}
                Handle:mesh_part_handle = MakeMeshPartHandle(Data)
                if (not (Handle.GetEntity[] = SphereMesh.Entity)) then return Fail("MakeMeshPartHandle did not carry mesh_part_handle_data.Entity")
                if (not (Handle.GetComponent[] = SphereMesh)) then return Fail("MakeMeshPartHandle did not carry mesh_part_handle_data.MeshComponent into Component")
                if (not (Handle.GetMeshPart[] = SphereMesh.Body)) then return Fail("MakeMeshPartHandle did not carry mesh_part_handle_data.MeshPart")
                EmptyData:mesh_part_handle_data = mesh_part_handle_data{Entity := false, MeshComponent := false, MeshPart := false}
                Empty:mesh_part_handle = MakeMeshPartHandle(EmptyData)
                if (Empty.GetEntity[] or Empty.GetComponent[] or Empty.GetMeshPart[]) then return Fail("MakeMeshPartHandle of unset data produced a handle with an accessible field")
                return Succeed()
            return Fail("Failed to find simulation entity")

        # Reuse across calls is checked natively by SharedMeshHitWhenGenerationDisabled.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_Handles_DummyMeshPartHandle<epic_internal><native_callable>()<suspends>:test_physics_result =
            Cache:mesh_part_cache = mesh_part_cache{}
            Dummy:mesh_part_handle = Cache.DummyMeshPartHandle
            if (Dummy.GetEntity[] or Dummy.GetComponent[] or Dummy.GetMeshPart[]) then return Fail("The dummy mesh_part_handle had an accessible field")
            return Succeed()

        # Handles built natively by a real query.
        @experimental
        @available{MinUploadedAtFNVersion := 4300}
        Test_Handles_FromSweepQuery<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                LeftRightCube := Init_LeftRightCube(Sim, ?Translation:=LocationOffset)
                StartPos:vector3 = vector3{Left:=200.0, Up:=0.0, Forward:=0.0} + LocationOffset
                SphereMesh := Init_Sphere(Sim, StartPos)
                SphereMesh.Body.SetCollidable(true)
                LeftRightCube.Left.SetCollidable(true)
                LeftRightCube.Right.SetCollidable(true)
                Sleep(0.1)
                Displacement:vector3 = vector3{Left:=-200.0, Up:=0.0, Forward:=0.0}
                var CubeHits:int = 0
                for (Hit : SphereMesh.Entity.FindSweepHits(Displacement)):
                    Source:entity_handle = Hit.SourceMeshHandle
                    if (not (Source.GetEntity[] = SphereMesh.Entity)) then return Fail("A sweep hit's SourceMeshHandle, used as an entity_handle, did not name the sphere's entity")
                    Target:component_handle(mesh_component) = Hit.TargetMeshHandle
                    if (Target.GetComponent[] = LeftRightCube):
                        set CubeHits += 1
                        if (not (Hit.TargetMeshHandle.GetEntity[] = LeftRightCube.Entity)) then return Fail("A sweep hit on the LeftRightCube did not name its entity")
                        if:
                            TargetPart := Hit.TargetMeshHandle.GetMeshPart[]
                        then:
                            if (TargetPart <> LeftRightCube.Left and TargetPart <> LeftRightCube.Right) then return Fail("A sweep hit on the LeftRightCube named a mesh_part that is neither Left nor Right")
                        else:
                            return Fail("A sweep hit on the LeftRightCube had no mesh_part")
                if (CubeHits = 0) then return Fail("Expected at least one sweep hit against the LeftRightCube")
                return Succeed(?AdditionalInfo := "Checked {CubeHits} hit(s) against the LeftRightCube")
            return Fail("Failed to find simulation entity")

        SetupTestPredicts<epic_internal><native_callable>(Sim:entity):test_physics_predicts_component = 
            NativeEntity:entity = entity{}
            TestPredictsComponent:test_physics_predicts_component = test_physics_predicts_component{Entity := NativeEntity}
            NativeEntity.AddComponents(array{TestPredictsComponent})
            Sim.AddEntities(array{NativeEntity})
            TestPredictsComponent.Test_PredictsSetup()
            return TestPredictsComponent

        @experimental
        Test_MaxAngularVelocity<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                SphereA := Init_Sphere(Sim, vector3{Left:=0.0,Up:=0.0,Forward:=0.0} + LocationOffset) # Sphere that will have its max angular velocity set
                SphereB := Init_Sphere(Sim, vector3{Left:=200.0,Up:=0.0,Forward:=0.0} + LocationOffset) # Unmodified sphere for comparison
                # Run
                SphereA.Body.SetOverridesMaxAngularVelocity(true)
                if (SphereA.Body.GetOverridesMaxAngularVelocity() <> true) then return Fail("Didn't set OverridesMaxAngularVelocity")
                SetMaxAngularVelocityDegs:float = 5.0 # Should barely be able to rotate at all
                SphereA.Body.SetMaxAngularVelocityDegs(SetMaxAngularVelocityDegs) 
                MaxAngularVelocityDegs:float = SphereA.Body.GetMaxAngularVelocityDegs()
                if:
                    not IsAlmostEqual[MaxAngularVelocityDegs, SetMaxAngularVelocityDegs, UE_KINDA_SMALL_NUMBER]
                then: 
                    return Fail("Didn't set MaxAngularVelocityDegs. Expected {SetMaxAngularVelocityDegs}, got {MaxAngularVelocityDegs}")
                SphereA.Body.SetDynamic(true)
                SphereA.Body.SetGravityEnabled(false)
                SphereB.Body.SetDynamic(true)
                SphereB.Body.SetGravityEnabled(false)
                SphereA.Body.ApplyAngularImpulse(vector3{Left:=100.0,Up:=0.0,Forward:=0.0})
                SphereB.Body.ApplyAngularImpulse(vector3{Left:=100.0,Up:=0.0,Forward:=0.0})
                Sleep(1.0)
                AAngularSpeed:float = SphereA.Body.GetAngularVelocity().Length()
                BAngularSpeed:float = SphereB.Body.GetAngularVelocity().Length()
                if (AAngularSpeed >= BAngularSpeed) then return Fail("SphereA isn't rotating slower than SphereB. SphereA's angular speed {AAngularSpeed} rads vs SphereB's angular speed {BAngularSpeed} rads")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_SleepType<epic_internal>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                # Init
                Sphere := Init_Sphere(Sim, vector3{Left:=0.0,Up:=0.0,Forward:=0.0} + LocationOffset)
                # TODO: Is there a good way to test sleeping in Verse? This'll just be a basic setter/getter test for now
                Sphere.Body.SetSleepType(ue_phys_sleep_type.MaterialSleep)
                if(Sphere.Body.GetSleepType() <> ue_phys_sleep_type.MaterialSleep) then return Fail("Did not set sleep type")
                Sphere.Body.SetSleepType(ue_phys_sleep_type.NeverSleep)
                if(Sphere.Body.GetSleepType() <> ue_phys_sleep_type.NeverSleep) then return Fail("Did not set sleep type")
                return Succeed()
            return Fail("Failed to find simulation entity")

        @experimental
        Test_UE_Collision_Material<epic_internal>()<suspends>:test_physics_result =
            Ret := SpawnRestitutionTest()
            if:
                RetVals := Ret?
            then:
                Sphere1 := RetVals(0)
                Sphere2 := RetVals(1)
                Ground := RetVals(2)
                Ground.Body.SetCollisionMaterial(collision_material{Restitution:=0.5})
                # Spheres have equal restitution
                Sphere1.Body.SetCollisionMaterial(collision_material{Restitution:=1.0}) 
                # ue_collision_material's Restitution is a dead variable. See: CL 52181211
                Sphere1.Body.SetUE_CollisionMaterial(ue_collision_material{RestitutionCombineMode:=ue_phys_mat_combine_mode.EMax}) # UE collision material with different RestitutionCombineMode
                Sphere2.Body.SetCollisionMaterial(collision_material{Restitution:=1.0}) 
                AfterSet:collision_material := Sphere2.Body.GetCollisionMaterial() 
                if(AfterSet.Restitution <> 1.0) then return Fail("SetCollisionMaterial didn't set")
                MaxHeightsRet := RestitutionTestRecordMaxHeights(Sphere1, Sphere2)
                Sphere1MaxHeight := MaxHeightsRet(0)
                Sphere2MaxHeight := MaxHeightsRet(1)
                # Sphere1 should bounce higher (Max(Sphere1, Ground) = Sphere1's restitution)
                if(Sphere1MaxHeight <= Sphere2MaxHeight) then return Fail("Restitution combine mode didn't work. Sphere1MaxHeight: {Sphere1MaxHeight}, Sphere2MaxHeight: {Sphere2MaxHeight}")
                return Succeed()
            return Fail("Failed to SpawnRestitutionTest")

        # How the <epic_internal> ue_collision_material interacts when <public> collision_material API runs
        @experimental
        Test_UE_Collision_Material_PublicAPI_Interaction<epic_internal>()<suspends>:test_physics_result =
            Ret := SpawnRestitutionTest()
            if:
                RetVals := Ret?
            then:
                # All the same setup as Test_UE_Collision_Material, but now apply restitution through collision_material API
                Sphere1 := RetVals(0)
                Sphere2 := RetVals(1)
                Ground := RetVals(2)
                Ground.Body.SetCollisionMaterial(collision_material{Restitution:=0.5})
                Sphere1.Body.SetUE_CollisionMaterial(ue_collision_material{Restitution:=0.0, RestitutionCombineMode:=ue_phys_mat_combine_mode.EMax}) # UE collision material with different RestitutionCombineMode
                AfterSet:ue_collision_material := Sphere1.Body.GetUE_CollisionMaterial() 
                if(AfterSet.RestitutionCombineMode <> ue_phys_mat_combine_mode.EMax) then return Fail("SetUE_CollisionMaterial didn't set")
                Sphere2.Body.SetCollisionMaterial(collision_material{Restitution:=1.0}) 
                # Spheres should have equal restitution, but Sphere1 should still retain the RestitutionCombineMode from ue_collision_material
                Sphere1.Body.SetCollisionMaterial(collision_material{Restitution:=1.0}) 
                MaxHeightsRet := RestitutionTestRecordMaxHeights(Sphere1, Sphere2)
                Sphere1MaxHeight := MaxHeightsRet(0)
                Sphere2MaxHeight := MaxHeightsRet(1)
                # Sphere1 should bounce higher (Max(Sphere1, Ground) = Sphere1's restitution)
                if(Sphere1MaxHeight <= Sphere2MaxHeight) then return Fail("Restitution combine mode didn't work. Sphere1MaxHeight: {Sphere1MaxHeight}, Sphere2MaxHeight: {Sphere2MaxHeight}")
                return Succeed()
            return Fail("Failed to SpawnRestitutionTest")

        # ----------------------------------------------------------------------
        # mesh_component.CanAffectNavigation
        #
        # Lives with the physics tests because navigation contribution is driven by the mesh's collision, so
        # these reuse Init_Sphere above. The native half of the behaviour (the value reaching the rigid body
        # and the Mass collision settings fragment) is asserted in SceneGraphPhysicsTests.cpp.
        # ----------------------------------------------------------------------

        # The field is settable at runtime, i.e. after the mesh is already in the scene, not just at
        # construction. Reads go through the public getter so this exercises the API a creator would write.
        @experimental
        Test_CanAffectNavigation<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                SphereMesh := Init_Sphere(Sim, vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset)

                if (SphereMesh.CanAffectNavigation = false) then return Fail("CanAffectNavigation should default to true")

                set SphereMesh.CanAffectNavigation = false
                if (SphereMesh.CanAffectNavigation = true) then return Fail("Setting CanAffectNavigation to false while in the scene didn't take")

                set SphereMesh.CanAffectNavigation = true
                if (SphereMesh.CanAffectNavigation = false) then return Fail("Setting CanAffectNavigation back to true while in the scene didn't take")

                # Writing the value it already holds must be accepted and leave it unchanged. Whether the native
                # setter early-outs and skips re-dirtying navigation is not observable from Verse.
                set SphereMesh.CanAffectNavigation = true
                if (SphereMesh.CanAffectNavigation = false) then return Fail("Redundant write of the same value cleared CanAffectNavigation")

                return Succeed()
            return Fail("Failed to find simulation entity")

        # CanAffectNavigation and Collidable are separate switches: a mesh can block movement without cutting
        # the navmesh, and vice versa. Neither setter may disturb the other.
        @experimental
        Test_CanAffectNavigationIsIndependentOfCollidable<epic_internal><native_callable>()<suspends>:test_physics_result =
            if:
                Sim := Entity.GetSimulationEntity[]
            then:
                SphereMesh := Init_Sphere(Sim, vector3{Left:=0.0,Up:=150.0,Forward:=0.0} + LocationOffset)

                set SphereMesh.CanAffectNavigation = false
                if (SphereMesh.Collidable = false) then return Fail("Clearing CanAffectNavigation also cleared Collidable")

                set SphereMesh.Collidable = false
                if (SphereMesh.CanAffectNavigation = true) then return Fail("Clearing Collidable restored CanAffectNavigation")

                set SphereMesh.CanAffectNavigation = true
                if (SphereMesh.Collidable = true) then return Fail("Restoring CanAffectNavigation also restored Collidable")

                return Succeed()
            return Fail("Failed to find simulation entity")

    @hide_in_editor
    test_physics_predicts_component<native><epic_internal> := class<final_super><epic_internal>(component):

        InvokedPredictsFunc<epic_internal><native>()<predicts>:void
        PredictsEvent<epic_internal><native><predicts>:listenable() = subscribable_event_intrnl(){} 

        Test_PredictsSetup<epic_internal><native_callable>():void = 
            PredictsEvent.Subscribe(InvokedPredictsFunc)
