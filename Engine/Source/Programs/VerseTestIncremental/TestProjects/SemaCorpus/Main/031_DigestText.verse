# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The text of the digest: `semacompare Main` lists each line of the digest the queries make of the package next to the Legacy compiler's, by the definition it is of. Here the forms the digest prints in a way of its own. Every line `semacompare Main` lists of this file is expected to be `same`.

dt_box(t:type) := class{}
dt_elem := ?int
dt_fn := type{_(:int):int}
dt_gen := type{_(T:type, :T):T}

# An alias that is the argument of a parametric type is printed as the type it names. An alias in the argument is printed as it is.
DtTopAlias():?dt_box(dt_elem) = false
DtSeparate1():int = 0
DtNestedAlias():?dt_box([]dt_elem) = false
DtSeparate2():int = 0
DtPairAlias():?dt_box(tuple(dt_elem, []dt_elem)) = false
DtSeparate3():int = 0

# A function type that is such an argument, with and without type variables of its own
DtFnAlias():?dt_box(dt_fn) = false
DtSeparate4():int = 0
DtGenInBox():?dt_box(dt_gen) = false
DtSeparate5():int = 0
DtGenTuple(X:tuple(dt_gen, ?dt_box(dt_gen))):int = 0

# A function type with type variables of its own in a class
dt_fn_holder := class:
    DtHeldFn:?type{_(T:type, :T):T}
    DtHeldMethod(F:type{_(:u where u:type):u}, G:dt_gen):void = {}

# `(local:)` on a parameter that has the name of a definition of the module
DtLocalShadow:int = 1
DtUsesLocal((local:)DtLocalShadow:int):int = 0

# A member with the name the digest gives a variance member of its class: the digest's member has a number
dt_taken(t:type) := class:
    DtTakenField:t
    Main_dt_taken_Variance:int = 0
