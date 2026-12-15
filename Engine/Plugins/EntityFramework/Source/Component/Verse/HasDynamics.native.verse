# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/SpatialMath }
using { /Verse.org/Native }
using { /Verse.org/Simulation }
using { /Verse.org/Temporary/EpicGamesRestricted/Network }

@doc("Gives access to the motion of the physics bodies of a mesh part.\n{
     }  * If the mesh part has more than one physics body, the functions treat the bodies as one aggregate body: a single body with their total mass, combined center of mass and combined inertia. Functions that read motion return the motion of the aggregate body. Functions that change motion give each body the change that it would have as part of the aggregate body.\n{
     }  * Bodies that are not joined together then move apart over time, but the instantaneous result is the same as for the aggregate body.\n{
     }  * The functions that change motion apply only the change that the call causes. They do not apply the forces that keep moving bodies together.\n{
     }  * Kinematic bodies are part of the aggregate body, with the mass and inertia that they would have if they were dynamic. The functions that change motion calculate the change for the whole aggregate body, but they change only the dynamic bodies. Kinematic bodies keep their own motion.\n{
     }  * A mesh part becomes physical when it first has collision or queries, or is made dynamic. It then stays physical while it is in the simulation. Before a mesh part is physical, the functions that read motion or mass return `NaN`, and the functions that change motion have no effect. The speed limits are kept, and apply when the mesh part becomes physical. This behavior may change in a future version.")
@experimental
@available{MinUploadedAtFNVersion := 4100}
has_dynamics<epic_internal><native> := interface<epic_internal>(has_mesh_part_support):

    @doc("Returns true if the mesh part has at least one physics body and all of its bodies are dynamic (simulated by the physics engine). A sleeping body counts as dynamic.\n{
         }  * If any body is kinematic, returns false.")
    GetDynamic<epic_internal><final><native_callable>()<reads>:logic = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetDynamicImpl()
        return false

    @doc("Makes all of this mesh part's physics bodies dynamic (`true`) or kinematic (`false`).\n{
         }  * `SetDynamic(true)` makes the mesh part physical, if it is not physical yet.")
    SetDynamic<epic_internal><final><native_callable>(In:logic)<transacts>:void = 
        if:
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.SetDynamicImpl(In)

    @doc("Applies a linear impulse at the combined center of mass of this mesh part's physics bodies, in global space, in newton-seconds.\n{
         }  * If the mesh part has more than one physics body, divides the impulse between the bodies in proportion to their mass. Every body gets the same change in velocity, so the bodies do not start to rotate.\n{
         }  * The change in velocity is visible after the next simulation step.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `LinearImpulse` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties, or if the values calculated for the physics bodies are not finite. A rejected call applies no impulse, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    ApplyLinearImpulse<epic_internal><final><native_callable>(LinearImpulse:vector3)<transacts>:void = 
        if: 
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.ApplyLinearImpulseImpl(LinearImpulse)

    @doc("Applies an angular impulse to this mesh part's physics bodies, in global space, in newton-meter-seconds.\n{
         }  * The direction of `AngularImpulse` is the rotation axis.\n{
         }  * If the mesh part has more than one physics body, gives each body the change in motion that it would have as part of the aggregate body. The bodies start to rotate about their combined center of mass, and the velocity of that point does not change.\n{
         }  * The change in angular velocity is visible after the next simulation step.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `AngularImpulse` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the values calculated for the physics bodies are not finite. A rejected call applies no impulse, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    ApplyAngularImpulse<epic_internal><final><native_callable>(AngularImpulse:vector3)<transacts>:void = 
        if: 
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.ApplyAngularImpulseImpl(AngularImpulse)

    @doc("Returns the linear velocity of this mesh part, in global space, in meters per second.\n{
         }  * If the mesh part has more than one physics body, returns the velocity of their combined center of mass. This is the mean of the body velocities, weighted by body mass.\n{
         }  * Returns `NaN` in all components if the mesh part has no physics body or is not yet physical, if it has more than one body and their total mass is too small for the physics engine to combine their mass properties, or if the result is not finite.")
    GetLinearVelocity<epic_internal><final><native_callable>()<reads>:vector3 = 
        if: 
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetLinearVelocityImpl()
        return vector3{Left:=NaN,Up:=NaN,Forward:=NaN}

    @doc("Sets the linear velocity of this mesh part, in global space, in meters per second.\n{
         }  * If the mesh part has more than one physics body, sets the velocity of their combined center of mass. Every body gets the same change in velocity, so any rotation of the bodies does not change.\n{
         }  * If all bodies are dynamic, `GetLinearVelocity` returns the new velocity immediately, without waiting for a simulation step. If some bodies are kinematic, they keep their own velocity, so `GetLinearVelocity` returns a value that includes their velocity.\n{
         }  * Wakes the bodies if they are asleep.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `NewLinearVelocity` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties, or if the values calculated for the physics bodies are not finite. A rejected call does not change the velocity, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    SetLinearVelocity<epic_internal><final><native_callable>(NewLinearVelocity:vector3)<transacts>:void = 
        if: 
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.SetLinearVelocityImpl(NewLinearVelocity)

    @doc("Returns the angular velocity of this mesh part, in global space, in radians per second.\n{
         }  * The direction of the result is the rotation axis, and its length is the angular speed.\n{
         }  * If the mesh part has more than one physics body, treats the bodies as one aggregate body. The result is their total angular momentum about their combined center of mass, multiplied by the inverse of their combined inertia tensor about that point. If the bodies move together rigidly, this is the angular velocity that they share.\n{
         }  * Returns `NaN` in all components if the mesh part has no physics body or is not yet physical, if it has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the result is not finite.")
    GetAngularVelocity<epic_internal><final><native_callable>()<reads>:vector3 = 
        if: 
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetAngularVelocityImpl()
        return vector3{Left:=NaN,Up:=NaN,Forward:=NaN}

    @doc("Sets the angular velocity of this mesh part, in global space, in radians per second.\n{
         }  * The direction of `NewAngularVelocity` is the rotation axis, and its length is the angular speed.\n{
         }  * If the mesh part has more than one physics body, adds a rotation of the aggregate body about the combined center of mass of the bodies, so that the angular velocity of the aggregate body becomes `NewAngularVelocity`. The velocity of the combined center of mass does not change.\n{
         }  * If all bodies are dynamic, `GetAngularVelocity` returns the new angular velocity immediately, without waiting for a simulation step. If some bodies are kinematic, they keep their own velocities, so `GetAngularVelocity` returns a value that includes their motion.\n{
         }  * Wakes the bodies if they are asleep.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `NewAngularVelocity` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the values calculated for the physics bodies are not finite. A rejected call does not change the angular velocity, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    SetAngularVelocity<epic_internal><final><native_callable>(NewAngularVelocity:vector3)<transacts>:void = 
        if: 
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.SetAngularVelocityImpl(NewAngularVelocity)

    @doc("Applies a force at the combined center of mass of this mesh part's physics bodies, in global space, in newtons.\n{
         }  * If the mesh part has more than one physics body, divides the force between the bodies in proportion to their mass. Every body gets the same acceleration, so the bodies do not start to rotate.\n{
         }  * The change in velocity is visible after the next simulation step.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `Force` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties, or if the values calculated for the physics bodies are not finite. A rejected call applies no force, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    ApplyForce<epic_internal><final><native_callable>(Force:vector3)<transacts>:void = 
        if: 
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.ApplyForceImpl(Force)

    @doc("Applies a torque to this mesh part's physics bodies, in global space, in newton-meters.\n{
         }  * The direction of `Torque` is the rotation axis.\n{
         }  * If the mesh part has more than one physics body, gives each body the force and torque that give it the acceleration it would have as part of the aggregate body. The combined center of mass does not accelerate.\n{
         }  * The change in angular velocity is visible after the next simulation step.\n{
         }  * The forces and torques on the bodies depend only on `Torque`, and not on the existing motion of the bodies.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `Torque` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the values calculated for the physics bodies are not finite. A rejected call applies no torque, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    ApplyTorque<epic_internal><final><native_callable>(Torque:vector3)<transacts>:void = 
        if: 
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.ApplyTorqueImpl(Torque)

    @doc("Applies a linear impulse at a position, in newton-seconds. `Position` is in world space, in centimeters.\n{
         }  * The impulse acts as if `Position` were a point of the mesh part. `Position` does not have to be on a physics body. An impulse that does not act through the center of mass also makes the mesh part start to rotate.\n{
         }  * If the mesh part has more than one physics body, gives each body the change in motion that it would have as part of the aggregate body.\n{
         }  * The change in velocity is visible after the next simulation step.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `LinearImpulse` or `Position` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the values calculated for the physics bodies are not finite. A rejected call applies no impulse, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    ApplyLinearImpulseAtPosition<epic_internal><final><native_callable>(LinearImpulse:vector3, Position:vector3)<transacts>:void =
        if:
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.ApplyLinearImpulseAtPositionImpl(LinearImpulse, Position)

    @doc("Applies a force at a position, in newtons. `Position` is in world space, in centimeters.\n{
         }  * The force acts as if `Position` were a point of the mesh part. `Position` does not have to be on a physics body. A force that does not act through the center of mass also makes the mesh part start to rotate.\n{
         }  * If the mesh part has more than one physics body, gives each body the force and torque that give it the acceleration it would have as part of the aggregate body.\n{
         }  * The change in velocity is visible after the next simulation step.\n{
         }  * Has no effect on kinematic bodies. They are still part of the calculation.\n{
         }  * Rejects the call if any component of `Force` or `Position` is `NaN`, `Inf` or `-Inf`, or if the mesh part has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the values calculated for the physics bodies are not finite. A rejected call applies no force, and logs a warning.\n{
         }  * Has no effect if the mesh part has no physics body or is not yet physical.")
    ApplyForceAtPosition<epic_internal><final><native_callable>(Force:vector3, Position:vector3)<transacts>:void =
        if:
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.ApplyForceAtPositionImpl(Force, Position)

    @doc("Returns the velocity of the point of this mesh part that is at `Position`, in meters per second. `Position` is in world space, in centimeters.\n{
         }  * The result is the linear velocity of the mesh part, plus the velocity that its rotation gives to that point. `Position` does not have to be on a physics body.\n{
         }  * If the mesh part has more than one physics body, uses the linear and angular velocity of the aggregate body.\n{
         }  * Returns `NaN` in all components if any component of `Position` is not finite, if the mesh part has no physics body or is not yet physical, if it has more than one body and their total mass is too small for the physics engine to combine their mass properties or their combined inertia tensor is too close to singular to invert accurately, or if the result is not finite.")
    GetVelocityAtPosition<epic_internal><final><native_callable>(Position:vector3)<reads>:vector3 =
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetVelocityAtPositionImpl(Position)
        return vector3{Left:=NaN,Up:=NaN,Forward:=NaN}

    @doc("Returns the total mass of this mesh part's physics bodies, in kilograms.\n{
         }  * Returns `NaN` if the mesh part has no physics body or is not yet physical, or if the total mass is not finite.\n{
         }  * A future version may return the mass even if the mesh part has not been made physical.")
    GetMass<epic_internal><final><native_callable>()<reads>:float = 
        if: 
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetMassImpl()
        return NaN

    @doc("Returns the maximum linear velocity of this mesh part's physics bodies, in meters per second. The limit is on the magnitude of the linear velocity.\n{
         }  * The limit applies to each physics body separately. If the mesh part has more than one body, returns the smallest of their limits.\n{
         }  * Returns `Inf` if there is no limit. By default there is no limit.\n{
         }  * Returns `NaN` if the mesh part has no physics body.")
    GetMaxLinearVelocity<epic_internal><final><native_callable>()<reads>:float =
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetMaxLinearVelocityImpl()
        return NaN

    @doc("Sets the maximum linear velocity of this mesh part's physics bodies, in meters per second. The limit is on the magnitude of the linear velocity.\n{
         }  * The limit applies to each physics body separately. It is not a limit on the motion of the aggregate body. When the mesh part rotates, a body that is far from the rotation axis reaches the limit first, and the limit then changes the rotation as well.\n{
         }  * On each simulation step, the physics simulation reduces the linear speed of a body that is faster than the limit.\n{
         }  * `0.0` stops all linear motion. `Inf` removes the limit.\n{
         }  * Also sets the limit on kinematic bodies. It has an effect when they become dynamic.\n{
         }  * Rejects the call if `NewMaxLinearVelocity` is `NaN` or negative. A rejected call does not change the limit, and logs a warning.\n{
         }  * If the mesh part is not yet physical, the limit is kept and applies when it becomes physical. Has no effect if the mesh part has no physics body.")
    SetMaxLinearVelocity<epic_internal><final><native_callable>(NewMaxLinearVelocity:float)<transacts>:void =
        if:
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.SetMaxLinearVelocityImpl(NewMaxLinearVelocity)

    @doc("Returns the maximum angular velocity of this mesh part's physics bodies, in radians per second. The limit is on the magnitude of the angular velocity.\n{
         }  * The limit applies to each physics body separately. If the mesh part has more than one body, returns the smallest of their limits.\n{
         }  * Returns `Inf` if there is no limit. By default, the limit is the value in the physics settings of the project.\n{
         }  * Returns `NaN` if the mesh part has no physics body.")
    GetMaxAngularVelocity<epic_internal><final><native_callable>()<reads>:float =
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetMaxAngularVelocityImpl()
        return NaN

    @doc("Sets the maximum angular velocity of this mesh part's physics bodies, in radians per second. The limit is on the magnitude of the angular velocity.\n{
         }  * The limit applies to each physics body separately. It is not a limit on the motion of the aggregate body.\n{
         }  * On each simulation step, the physics simulation reduces the angular speed of a body that is faster than the limit.\n{
         }  * `0.0` stops all rotation of each body. `Inf` removes the limit.\n{
         }  * Also sets the limit on kinematic bodies. It has an effect when they become dynamic.\n{
         }  * Rejects the call if `NewMaxAngularVelocity` is `NaN` or negative. A rejected call does not change the limit, and logs a warning.\n{
         }  * If the mesh part is not yet physical, the limit is kept and applies when it becomes physical. Has no effect if the mesh part has no physics body.")
    SetMaxAngularVelocity<epic_internal><final><native_callable>(NewMaxAngularVelocity:float)<transacts>:void =
        if:
            Part := mesh_part[Self]
        then:
            Part.HasDynamicsImpl.SetMaxAngularVelocityImpl(NewMaxAngularVelocity)

    @doc("Returns the position of the center of mass of this mesh part, in world space, in centimeters.\n{
         }  * If the mesh part has more than one physics body, returns their combined center of mass. Kinematic bodies are included, with the mass that they would have if they were dynamic.\n{
         }  * Returns `NaN` in all components if the mesh part has no physics body or is not yet physical, if it has more than one body and their total mass is too small for the physics engine to combine their mass properties, or if the result is not finite.\n{
         }  * A future version may return the center of mass even if the mesh part has not been made physical.")
    GetCenterOfMassPosition<epic_internal><final><native_callable>()<reads>:vector3 =
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasDynamicsImpl.GetCenterOfMassPositionImpl()
        return vector3{Left:=NaN,Up:=NaN,Forward:=NaN}

    # The accessors are not overloads of the functions they call: overloading a <native_callable> name crashes VNI generation.

    @doc("Whether all of this mesh part's physics bodies are dynamic.")
    @available{MinUploadedAtFNVersion := 4500}
    var<private> Dynamic<epic_internal><getter(GetDynamicField)><setter(SetDynamicField)>:logic = external{}
    @available{MinUploadedAtFNVersion := 4500}
    GetDynamicField<private>(:accessor)<transacts>:logic = GetDynamic()
    @available{MinUploadedAtFNVersion := 4500}
    SetDynamicField<private>(:accessor, In:logic)<transacts>:void = SetDynamic(In)

    @doc("The linear velocity of this mesh part, in global space, in meters per second.")
    @available{MinUploadedAtFNVersion := 4500}
    var<private> LinearVelocity<epic_internal><getter(GetLinearVelocityField)><setter(SetLinearVelocityField)>:vector3 = external{}
    @available{MinUploadedAtFNVersion := 4500}
    GetLinearVelocityField<private>(:accessor)<transacts>:vector3 = GetLinearVelocity()
    @available{MinUploadedAtFNVersion := 4500}
    SetLinearVelocityField<private>(:accessor, In:vector3)<transacts>:void = SetLinearVelocity(In)
    @available{MinUploadedAtFNVersion := 4500}
    GetLinearVelocityField<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetLinearVelocity().Forward
            "Left" => GetLinearVelocity().Left
            "Up" => GetLinearVelocity().Up
            _ => Err("Unknown member name")
    @available{MinUploadedAtFNVersion := 4500}
    SetLinearVelocityField<private>(Accessor:accessor, MemberName:[]char, In:float)<transacts>:void =
        var Vector:vector3 = GetLinearVelocity()
        case(MemberName):
            "Forward" => set Vector.Forward = In
            "Left" => set Vector.Left = In
            "Up" => set Vector.Up = In
            _ => Err("Unknown member name")
        SetLinearVelocity(Vector)

    @doc("The angular velocity of this mesh part, in global space, in radians per second. The direction is the rotation axis, and the length is the angular speed.")
    @available{MinUploadedAtFNVersion := 4500}
    var<private> AngularVelocity<epic_internal><getter(GetAngularVelocityField)><setter(SetAngularVelocityField)>:vector3 = external{}
    @available{MinUploadedAtFNVersion := 4500}
    GetAngularVelocityField<private>(:accessor)<transacts>:vector3 = GetAngularVelocity()
    @available{MinUploadedAtFNVersion := 4500}
    SetAngularVelocityField<private>(:accessor, In:vector3)<transacts>:void = SetAngularVelocity(In)
    @available{MinUploadedAtFNVersion := 4500}
    GetAngularVelocityField<private>(Accessor:accessor, MemberName:[]char)<transacts>:float =
        case(MemberName):
            "Forward" => GetAngularVelocity().Forward
            "Left" => GetAngularVelocity().Left
            "Up" => GetAngularVelocity().Up
            _ => Err("Unknown member name")
    @available{MinUploadedAtFNVersion := 4500}
    SetAngularVelocityField<private>(Accessor:accessor, MemberName:[]char, In:float)<transacts>:void =
        var Vector:vector3 = GetAngularVelocity()
        case(MemberName):
            "Forward" => set Vector.Forward = In
            "Left" => set Vector.Left = In
            "Up" => set Vector.Up = In
            _ => Err("Unknown member name")
        SetAngularVelocity(Vector)

    @doc("The maximum linear velocity of this mesh part's physics bodies, in meters per second.")
    @available{MinUploadedAtFNVersion := 4500}
    var<private> MaxLinearVelocity<epic_internal><getter(GetMaxLinearVelocityField)><setter(SetMaxLinearVelocityField)>:float = external{}
    @available{MinUploadedAtFNVersion := 4500}
    GetMaxLinearVelocityField<private>(:accessor)<transacts>:float = GetMaxLinearVelocity()
    @available{MinUploadedAtFNVersion := 4500}
    SetMaxLinearVelocityField<private>(:accessor, In:float)<transacts>:void = SetMaxLinearVelocity(In)

    @doc("The maximum angular velocity of this mesh part's physics bodies, in radians per second.")
    @available{MinUploadedAtFNVersion := 4500}
    var<private> MaxAngularVelocity<epic_internal><getter(GetMaxAngularVelocityField)><setter(SetMaxAngularVelocityField)>:float = external{}
    @available{MinUploadedAtFNVersion := 4500}
    GetMaxAngularVelocityField<private>(:accessor)<transacts>:float = GetMaxAngularVelocity()
    @available{MinUploadedAtFNVersion := 4500}
    SetMaxAngularVelocityField<private>(:accessor, In:float)<transacts>:void = SetMaxAngularVelocity(In)

# Temp workaround for no support for <native> interface members:
# Not final, so a mesh_part whose bodies are simulated outside the scene graph, such as the body of an actor it stands for,
# can override these for its own bodies.
@available{MinUploadedAtFNVersion := 4100}
has_dynamics_impl<epic_internal><native> := class<epic_internal>():
    # The mesh_part that owns this impl, set by mesh_part's field initializer with InitializerSelf(mesh_part)
    @allow_self_reference
    @experimental
    Owner<native><epic_internal>:mesh_part

    GetDynamicImpl<epic_internal><native>()<reads>:logic
    SetDynamicImpl<epic_internal><native>(In:logic)<transacts>:void
    ApplyLinearImpulseImpl<epic_internal><native>(LinearImpulse:vector3)<transacts>:void
    ApplyAngularImpulseImpl<epic_internal><native>(AngularImpulse:vector3)<transacts>:void
    GetLinearVelocityImpl<epic_internal><native>()<reads>:vector3
    SetLinearVelocityImpl<epic_internal><native>(LinearVelocity:vector3)<transacts>:void
    GetAngularVelocityImpl<epic_internal><native>()<reads>:vector3
    SetAngularVelocityImpl<epic_internal><native>(AngularVelocity:vector3)<transacts>:void
    ApplyForceImpl<epic_internal><native>(Force:vector3)<transacts>:void
    ApplyTorqueImpl<epic_internal><native>(Torque:vector3)<transacts>:void
    ApplyLinearImpulseAtPositionImpl<epic_internal><native>(LinearImpulse:vector3, Position:vector3)<transacts>:void
    ApplyForceAtPositionImpl<epic_internal><native>(Force:vector3, Position:vector3)<transacts>:void
    GetVelocityAtPositionImpl<epic_internal><native>(Position:vector3)<reads>:vector3
    GetMassImpl<epic_internal><native>()<reads>:float
    GetMaxLinearVelocityImpl<epic_internal><native>()<reads>:float
    SetMaxLinearVelocityImpl<epic_internal><native>(MaxLinearVelocity:float)<transacts>:void
    GetMaxAngularVelocityImpl<epic_internal><native>()<reads>:float
    SetMaxAngularVelocityImpl<epic_internal><native>(MaxAngularVelocity:float)<transacts>:void
    GetCenterOfMassPositionImpl<epic_internal><native>()<reads>:vector3

    @replicated("RepNotify")
    var IsDynamicInternal<private><native>:logic = false
    OnRep_IsDynamicInternal<private><native>():void
