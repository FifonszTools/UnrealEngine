# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Parametric unions: their declarations, and their instances in type positions.

# A payload that is the type parameter, and one that is not
pun_option(t:type) := union{Some : t, None : void}

# Two type parameters
pun_either(a:type, b:type) := union{L : a, R : b}

# The type parameter inside a type former
pun_pair(t:type) := union{Pair : tuple(t, t), Nil : void}
pun_list(t:type) := union{Items : []t, Maybe : ?t, Keyed : [int]t}

# A parameter of a function type, and both sides of one
pun_contra(t:type) := union{F : t->int}
pun_inv(t:type) := union{F : t->t}

# No use of the type parameter
pun_phantom(t:type) := union{A : void}

# An instance of a parametric class and of another parametric union as a payload
pun_node(t:type) := class{Value : t}
pun_holder(t:type) := union{Node : pun_node(t), Inner : pun_option(t)}

# Open and closed
pun_open(t:type) := union<open>{Some : t, None : void}
pun_closed(t:type) := union<closed>{Some : t, None : void}

# An instance in a type position
PunTake(U:pun_option(int)):void = {}
PunGive(U:pun_option(int)):pun_option(int) = U
PunBoth(U:pun_either(int, string)):void = {}
PunNested(U:pun_option(pun_option(int))):void = {}
PunArray(U:[]pun_option(int)):void = {}
PunOption(U:?pun_pair(float)):void = {}
PunFunction(F:pun_option(int)->pun_option(string)):void = {}

# A wider instance takes a narrower one, and the other way around for a parameter of a function
PunWiden(U:pun_option(int)):pun_option(rational) = U
PunNarrow(U:pun_contra(rational)):pun_contra(int) = U
PunSame(U:pun_phantom(int)):pun_phantom(string) = U

# An instance as the type of a field, of a class and of a parametric class
pun_fields := class:
    A : pun_option(int)
    B : pun_either(int, string)
pun_fields_of(t:type) := class{A : pun_option(t)}

# An instance in an alias, and as the payload of a union
pun_int_option := pun_option(int)
PunAlias(U:pun_int_option):pun_option(int) = U
pun_plain := union{One : pun_option(int), Other : pun_either(int, pun_option(string))}

# A function of a type variable
PunOf(U:pun_option(t) where t:type):pun_option(t) = U
