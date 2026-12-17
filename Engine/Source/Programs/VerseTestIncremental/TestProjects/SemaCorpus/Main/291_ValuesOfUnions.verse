# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Values of unions, each program in two orders: module data and a member default made by variants, an alias of an instance named in a case arm, a union that holds an instance of a parametric class over itself, the join of variants of one union and of two, and an alias of a union named for its variant

# module data made by variant, as written
Uv1aM1X:uv1a_m1u = uv1a_m1u.Uv1aA(1)

uv1a_m1u := union{Uv1aA:int, Uv1aB:float}

# module data made by variant, in the other order
uv1b_m1u := union{Uv1bA:int, Uv1bB:float}

Uv1bM1X:uv1b_m1u = uv1b_m1u.Uv1bA(1)

# module data made by nested variants, as written
Uv2aM2X:uv2a_m2u = uv2a_m2u.Uv2aB(option{uv2a_m2v.Uv2aC(1.0)})

uv2a_m2u := union{Uv2aA:int, Uv2aB:?uv2a_m2v}

uv2a_m2v := union{Uv2aC:float, Uv2aD:?uv2a_m2u}

# module data made by nested variants, in the other order
uv2b_m2v := union{Uv2bC:float, Uv2bD:?uv2b_m2u}

uv2b_m2u := union{Uv2bA:int, Uv2bB:?uv2b_m2v}

Uv2bM2X:uv2b_m2u = uv2b_m2u.Uv2bB(option{uv2b_m2v.Uv2bC(1.0)})

# alias of instance named in case arm, as written
uv3a_m3a := uv3a_m3p(int)

uv3a_m3p(uv3a_t:type) := union{Uv3aA:uv3a_t, Uv3aB:float}

Uv3aM3F(Uv3aX:uv3a_m3a):int = case(Uv3aX) { uv3a_m3a.Uv3aA(Uv3aI:int) => Uv3aI; _ => 0 }

Uv3aM3X:?uv3a_m3a = false

# alias of instance named in case arm, in the other order
Uv3bM3X:?uv3b_m3a = false

Uv3bM3F(Uv3bX:uv3b_m3a):int = case(Uv3bX) { uv3b_m3a.Uv3bA(Uv3bI:int) => Uv3bI; _ => 0 }

uv3b_m3p(uv3b_t:type) := union{Uv3bA:uv3b_t, Uv3bB:float}

uv3b_m3a := uv3b_m3p(int)

# union holds instance of class over itself, as written
uv4a_m4c(uv4a_t:type) := class:
    Uv4aV:?uv4a_t = false

uv4a_m4u := union{Uv4aA:uv4a_m4c(uv4a_m4u), Uv4aB:int}

Uv4aM4X:?uv4a_m4c(uv4a_m4u) = false

# union holds instance of class over itself, in the other order
Uv4bM4X:?uv4b_m4c(uv4b_m4u) = false

uv4b_m4u := union{Uv4bA:uv4b_m4c(uv4b_m4u), Uv4bB:int}

uv4b_m4c(uv4b_t:type) := class:
    Uv4bV:?uv4b_t = false

# join of variants of one union, as written
uv5a_m5u := union{Uv5aA:int, Uv5aB:float}

Uv5aM5F(Uv5aC:logic):uv5a_m5u = if (Uv5aC?) then uv5a_m5u.Uv5aA(1) else uv5a_m5u.Uv5aB(2.0)

Uv5aM5G():[]uv5a_m5u = array{uv5a_m5u.Uv5aA(1), uv5a_m5u.Uv5aB(2.0)}

# join of variants of one union, in the other order
Uv5bM5G():[]uv5b_m5u = array{uv5b_m5u.Uv5bA(1), uv5b_m5u.Uv5bB(2.0)}

Uv5bM5F(Uv5bC:logic):uv5b_m5u = if (Uv5bC?) then uv5b_m5u.Uv5bA(1) else uv5b_m5u.Uv5bB(2.0)

uv5b_m5u := union{Uv5bA:int, Uv5bB:float}

# join of variants of two unions, as written
uv6a_m6u := union{Uv6aA:int, Uv6aB:float}

uv6a_m6v := union{Uv6aC:int, Uv6aD:float}

Uv6aM6G():[]any = array{uv6a_m6u.Uv6aA(1), uv6a_m6v.Uv6aC(1)}

# join of variants of two unions, in the other order
Uv6bM6G():[]any = array{uv6b_m6u.Uv6bA(1), uv6b_m6v.Uv6bC(1)}

uv6b_m6v := union{Uv6bC:int, Uv6bD:float}

uv6b_m6u := union{Uv6bA:int, Uv6bB:float}

# member default made by variant of union that holds class, as written
uv7a_m7c := class:
    Uv7aV:uv7a_m7u = uv7a_m7u.Uv7aB(0)

uv7a_m7u := union{Uv7aA:?uv7a_m7c, Uv7aB:int}

# member default made by variant of union that holds class, in the other order
uv7b_m7u := union{Uv7bA:?uv7b_m7c, Uv7bB:int}

uv7b_m7c := class:
    Uv7bV:uv7b_m7u = uv7b_m7u.Uv7bB(0)

# alias of union named for variant, as written
uv8a_m8a := uv8a_m8u

uv8a_m8u := union{Uv8aA:int, Uv8aB:?uv8a_m8a}

Uv8aM8F():uv8a_m8a = uv8a_m8a.Uv8aB(option{uv8a_m8u.Uv8aA(1)})

# alias of union named for variant, in the other order
Uv8bM8F():uv8b_m8a = uv8b_m8a.Uv8bB(option{uv8b_m8u.Uv8bA(1)})

uv8b_m8u := union{Uv8bA:int, Uv8bB:?uv8b_m8a}

uv8b_m8a := uv8b_m8u
