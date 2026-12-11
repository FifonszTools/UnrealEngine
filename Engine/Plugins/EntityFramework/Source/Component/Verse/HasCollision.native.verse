# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/SpatialMath }
using { /Verse.org/Native }
using { /Verse.org/Simulation }
using { /Verse.org/Temporary/EpicGamesRestricted/Network }

# Temp workaround: Once <native> can be written in interfaces, this can be deleted; Construct these in-place in C++ in each <native> function, hiding this detail from Verse.
# Why this is needed: <reads> functions like GetCollisionMaterial cannot construct some invalid class to return in-place, as they're <reads> without <writes><allocates> (i.e.: Not <transacts>)
# Hence, they need a static to return if the mesh_part cast fails. While we could (probably) safely change <transacts> to <reads> later without breaking user-written code, 
# that's not a risk we *have* to take if we use this trick instead.
# Why not make collision_material use class<computes>?: We lock ourselves out of having mutables inside collision_material if we do that, and in a way that cannot be undone in prod. 
# Why not move these into the has_collision interface?: It creates weird problems if the interface is <native>. It seems to create V_BIND_FIELD's in the VNI that cause any native-bound (VCLASS_NativeBound)
# inheriting from the interface to expect the fields to be <native>. However, you can't write the keyword <native> within an interface yet, so that's unfixable. 
@available{MinUploadedAtFNVersion := 4100}
HasCollisionInvalids<epic_internal> := module:
    InvalidCollisionMaterial<epic_internal>:collision_material := MakeCollisionMaterial(0.0,0.0,0.0)

@experimental
@available{MinUploadedAtFNVersion := 4100}
has_collision<epic_internal><native> := interface<epic_internal>(has_mesh_part_support):

    @doc("True if any associated physics objects are physically collidable")
    GetCollidable<final><epic_internal><native_callable>()<reads>:logic = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.GetCollidableImpl()
        return false

    @doc("Set the physics collidability for all associated physics objects")
    SetCollidable<final><epic_internal><native_callable>(In:logic)<transacts>:void = 
        if:
            Part := mesh_part[Self]
        then:
            Part.HasCollisionImpl.SetCollidableImpl(In)

    GetCollisionMaterial<final><epic_internal><native_callable>()<reads>:collision_material = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.GetCollisionMaterialImpl()
        return HasCollisionInvalids.InvalidCollisionMaterial

    SetCollisionMaterial<final><epic_internal><native_callable>(In:collision_material)<transacts>:void = 
        if:
            Part := mesh_part[Self]
        then:
            Part.HasCollisionImpl.SetCollisionMaterialImpl(In)

    # The accessors are not overloads of the functions they call: overloading a <native_callable> name crashes VNI generation.

    @doc("True if any associated physics objects are physically collidable.")
    @available{MinUploadedAtFNVersion := 4500}
    var<private> Collidable<epic_internal><getter(GetCollidableField)><setter(SetCollidableField)>:logic = external{}
    @available{MinUploadedAtFNVersion := 4500}
    GetCollidableField<private>(:accessor)<transacts>:logic = GetCollidable()
    @available{MinUploadedAtFNVersion := 4500}
    SetCollidableField<private>(:accessor, In:logic)<transacts>:void = SetCollidable(In)

    # Naming convention was incorrect. None of this was ever <public> in prod, but could've been used internally. 
    # Hence, keep <epic_internal> forever, @deprecated, and remap to the correctly-named <public> versions
    @deprecated
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    GetCollisionEnteredEvent<epic_internal><final><native_callable>():listenable(generator(collision_hit)) = GetBeginCollisionEvent()
    @deprecated
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    GetCollisionExitedEvent<epic_internal><final><native_callable>():listenable(generator(collision_hit)) = GetEndCollisionEvent()
    @deprecated
    @experimental
    GetOverlapEnteredEvent<epic_internal><final><native_callable>():listenable(generator(overlap_hit)) = GetBeginOverlapEvent()
    @deprecated
    @experimental
    GetOverlapExitedEvent<epic_internal><final><native_callable>():listenable(generator(overlap_hit)) = GetEndOverlapEvent()
    # GetCollisionEvent is correct

    # Temp workaround: Once <native> can be written in interfaces, use the listenable that lives on the interfaces directly.
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    GetBeginCollisionEvent<epic_internal><final><native_callable>():listenable(generator(collision_hit)) = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.CollisionEnteredEventProxy
        return subscribable_event_intrnl(generator(collision_hit)){}

    # Temp workaround: Once <native> can be written in interfaces, use the listenable that lives on the interfaces directly.
    # NOTE: GetCollisionEvent remains <epic_internal> and may be removed. This is because at the time
    # of writing these functions, we'd prefer to replace collision_hit data with a handle type which
    # is given out by BeginCollidedEvent with continuously updating values, rather than a collision
    # event callback which is fired continuously.
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    GetCollisionEvent<epic_internal><final><native_callable>():listenable(generator(collision_hit)) = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.CollisionEventProxy
        return subscribable_event_intrnl(generator(collision_hit)){}

    # Temp workaround: Once <native> can be written in interfaces, use the listenable that lives on the interfaces directly.
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    GetEndCollisionEvent<epic_internal><final><native_callable>():listenable(generator(collision_hit)) = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.CollisionExitedEventProxy
        return subscribable_event_intrnl(generator(collision_hit)){}

    # Temp workaround: Once <native> can be written in interfaces, use the listenable that lives on the interfaces directly.
    @experimental
    GetBeginOverlapEvent<epic_internal><final><native_callable>():listenable(generator(overlap_hit)) = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.OverlapEnteredEventProxy
        return subscribable_event_intrnl(generator(overlap_hit)){}

    # Temp workaround: Once <native> can be written in interfaces, use the listenable that lives on the interfaces directly.
    @experimental
    GetEndOverlapEvent<epic_internal><final><native_callable>():listenable(generator(overlap_hit)) = 
        if:
            Part := mesh_part[Self]
        then:
            return Part.HasCollisionImpl.OverlapExitedEventProxy
        return subscribable_event_intrnl(generator(overlap_hit)){}



# Temp workaround for no support for <native> interface members:

@available{MinUploadedAtFNVersion := 4100}
has_collision_impl<epic_internal><native> := class<final><epic_internal>():
    # The mesh_part that owns this impl, set by mesh_part's field initializer with InitializerSelf(mesh_part)
    @allow_self_reference
    @experimental
    Owner<native><epic_internal>:mesh_part

    GetCollidableImpl<epic_internal><native>()<reads>:logic
    SetCollidableImpl<epic_internal><native>(In:logic)<transacts>:void
    GetCollisionMaterialImpl<epic_internal><native>()<reads>:collision_material
    SetCollisionMaterialImpl<epic_internal><native>(In:collision_material)<transacts>:void
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    CollisionEnteredEventImpl<epic_internal><native><final>:listenable(generator(collision_hit)) = subscribable_event_intrnl(generator(collision_hit)){}
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    CollisionEventImpl<epic_internal><native><final>:listenable(generator(collision_hit)) = subscribable_event_intrnl(generator(collision_hit)){}
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    CollisionExitedEventImpl<epic_internal><native><final>:listenable(generator(collision_hit)) = subscribable_event_intrnl(generator(collision_hit)){}

    @experimental
    OverlapEnteredEventImpl<epic_internal><native><final>:listenable(generator(overlap_hit)) = subscribable_event_intrnl(generator(overlap_hit)){}
    @experimental
    OverlapExitedEventImpl<epic_internal><native><final>:listenable(generator(overlap_hit)) = subscribable_event_intrnl(generator(overlap_hit)){}

    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    CollisionEnteredEventProxy<epic_internal><final>:listenable(generator(collision_hit)) = MakeProxyListenable(CollisionEnteredEventImpl)
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    CollisionEventProxy<epic_internal><final>:listenable(generator(collision_hit)) = MakeProxyListenable(CollisionEventImpl)
    @experimental
    @available{MinUploadedAtFNVersion := 4300}
    CollisionExitedEventProxy<epic_internal><final>:listenable(generator(collision_hit)) = MakeProxyListenable(CollisionExitedEventImpl)

    @experimental
    OverlapEnteredEventProxy<epic_internal><final>:listenable(generator(overlap_hit)) = MakeProxyListenable(OverlapEnteredEventImpl)
    @experimental
    OverlapExitedEventProxy<epic_internal><final>:listenable(generator(overlap_hit)) = MakeProxyListenable(OverlapExitedEventImpl)

    @replicated("RepNotify")
    var IsCollidableInternal<private><native>:logic = false
    OnRep_IsCollidableInternal<private><native>():void

    @replicated("RepNotify")
    var CollisionMaterialInternal<private><native>:collision_material = HasCollisionInvalids.InvalidCollisionMaterial
    OnRep_CollisionMaterialInternal<private><native>():void