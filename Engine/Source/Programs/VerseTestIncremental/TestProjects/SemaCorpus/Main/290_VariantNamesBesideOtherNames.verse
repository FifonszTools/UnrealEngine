# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Variants of unions beside other definitions of their names, each program in two orders: a variant named as its union, data named as a variant of a union found through a using, two unions with variants of one name, and a parameter, a member, a function and enumerators named as variants

# variant named as its union, as written
vn1a_n1u := union{vn1a_n1u:int, Vn1aB:float}

Vn1aN1X:?vn1a_n1u = false

# variant named as its union, in the other order
Vn1bN1X:?vn1b_n1u = false

vn1b_n1u := union{vn1b_n1u:int, Vn1bB:float}

# data named as variant of union found through using, as written
Vn2aN2M := module:
    vn2a_u<public> := union{Vn2aA:int, Vn2aB:float}

Vn2aN2K := module:
    using{Vn2aN2M}
    Vn2aX:?vn2a_u = false
    Vn2aA:int = 0

# data named as variant of union found through using, in the other order
Vn2bN2K := module:
    using{Vn2bN2M}
    Vn2bX:?vn2b_u = false
    Vn2bA:int = 0

Vn2bN2M := module:
    vn2b_u<public> := union{Vn2bA:int, Vn2bB:float}

# two unions with variants of one name, as written
vn3a_n3u := union{Vn3aA:int, Vn3aB:float}

vn3a_n3v := union{Vn3aA:float, Vn3aB:int}

Vn3aN3F():vn3a_n3u = vn3a_n3u.Vn3aA(1)

Vn3aN3G():vn3a_n3v = vn3a_n3v.Vn3aA(1.0)

# two unions with variants of one name, in the other order
Vn3bN3G():vn3b_n3v = vn3b_n3v.Vn3bA(1.0)

Vn3bN3F():vn3b_n3u = vn3b_n3u.Vn3bA(1)

vn3b_n3v := union{Vn3bA:float, Vn3bB:int}

vn3b_n3u := union{Vn3bA:int, Vn3bB:float}

# parameter named as variant, as written
vn4a_n4u := union{Vn4aA:int, Vn4aB:float}

Vn4aN4F(Vn4aA:vn4a_n4u):vn4a_n4u = Vn4aA

# parameter named as variant, in the other order
Vn4bN4F(Vn4bA:vn4b_n4u):vn4b_n4u = Vn4bA

vn4b_n4u := union{Vn4bA:int, Vn4bB:float}

# member named as variant, as written
vn5a_n5u := union{Vn5aA:int, Vn5aB:float}

vn5a_n5c := class:
    Vn5aA:?vn5a_n5u = false
    Vn5aB():vn5a_n5u = vn5a_n5u.Vn5aB(1.0)

# member named as variant, in the other order
vn5b_n5c := class:
    Vn5bA:?vn5b_n5u = false
    Vn5bB():vn5b_n5u = vn5b_n5u.Vn5bB(1.0)

vn5b_n5u := union{Vn5bA:int, Vn5bB:float}

# function named as variant, as written
vn6a_n6u := union{Vn6aA:int, Vn6aB:float}

Vn6aA():int = 0

Vn6aN6F():vn6a_n6u = vn6a_n6u.Vn6aA(Vn6aA())

# function named as variant, in the other order
Vn6bN6F():vn6b_n6u = vn6b_n6u.Vn6bA(Vn6bA())

Vn6bA():int = 0

vn6b_n6u := union{Vn6bA:int, Vn6bB:float}

# enumerators named as variants of union that holds enumeration, as written
vn7a_n7e := enum{Vn7aA, Vn7aB}

vn7a_n7u := union{Vn7aA:vn7a_n7e, Vn7aB:int}

Vn7aN7F():vn7a_n7u = vn7a_n7u.Vn7aA(vn7a_n7e.Vn7aB)

# enumerators named as variants of union that holds enumeration, in the other order
Vn7bN7F():vn7b_n7u = vn7b_n7u.Vn7bA(vn7b_n7e.Vn7bB)

vn7b_n7u := union{Vn7bA:vn7b_n7e, Vn7bB:int}

vn7b_n7e := enum{Vn7bA, Vn7bB}
