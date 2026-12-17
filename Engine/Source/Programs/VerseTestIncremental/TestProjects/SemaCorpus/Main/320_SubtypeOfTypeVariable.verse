# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

subtype_of_type_variable := module:
    # A constrained subtype of a type parameter that is bounded by a class, in the body of a parametric type and of a function
    stv_class_bound_uses_first := module:
        Give(X:t where t:castable_below(stv_thing)):void = Take(X)
        Take(Y:u where u:castable_subtype(stv_thing)):void = {}
        AsType(u:subtype(stv_thing)):type = castable_subtype(u)
        castable_below(u:subtype(stv_thing)) := castable_subtype(u)
        concrete_below(u:subtype(stv_thing)) := concrete_subtype(u)
        both_below(u:subtype(stv_thing)) := castable_concrete_subtype(u)
        stv_thing := class<concrete>{}

    stv_class_bound_uses_last := module:
        stv_thing := class<concrete>{}
        both_below(u:subtype(stv_thing)) := castable_concrete_subtype(u)
        concrete_below(u:subtype(stv_thing)) := concrete_subtype(u)
        castable_below(u:subtype(stv_thing)) := castable_subtype(u)
        AsType(u:subtype(stv_thing)):type = castable_subtype(u)
        Take(Y:u where u:castable_subtype(stv_thing)):void = {}
        Give(X:t where t:castable_below(stv_thing)):void = Take(X)

    # A constrained subtype of a type parameter bounded by any type, by comparable, by an interface and by another parameter
    stv_other_bounds_uses_first := module:
        any_castable(u:type) := castable_subtype(u)
        any_concrete(u:type) := concrete_subtype(u)
        comparable_concrete(u:subtype(comparable)) := concrete_subtype(u)
        face_castable(u:subtype(stv_face)) := castable_subtype(u)
        chain_castable(u:subtype(stv_face), v:subtype(u)) := castable_subtype(v)
        stv_holder(u:subtype(stv_face)) := class:
            Kind():type = castable_subtype(u)
        stv_face := interface{}

    stv_other_bounds_uses_last := module:
        stv_face := interface{}
        stv_holder(u:subtype(stv_face)) := class:
            Kind():type = castable_subtype(u)
        chain_castable(u:subtype(stv_face), v:subtype(u)) := castable_subtype(v)
        face_castable(u:subtype(stv_face)) := castable_subtype(u)
        comparable_concrete(u:subtype(comparable)) := concrete_subtype(u)
        any_concrete(u:type) := concrete_subtype(u)
        any_castable(u:type) := castable_subtype(u)
