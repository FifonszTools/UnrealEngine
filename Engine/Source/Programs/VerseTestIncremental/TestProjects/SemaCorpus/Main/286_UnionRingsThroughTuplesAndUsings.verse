# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Unions in rings through tuples, subtype, maps, interface methods, sub classes, structs, aliases and usings, each in two orders

# variant is tuple with class that holds union, as written
ut1a_t2u := union{Ut1aA:tuple(int, ?ut1a_t2c), Ut1aB:void}

ut1a_t2c := class:
    Ut1aV:?ut1a_t2u = false
    Ut1aW:tuple(?ut1a_t2u, int) = (false, 0)

# variant is tuple with class that holds union, in the other order
ut1b_t2c := class:
    Ut1bV:?ut1b_t2u = false
    Ut1bW:tuple(?ut1b_t2u, int) = (false, 0)

ut1b_t2u := union{Ut1bA:tuple(int, ?ut1b_t2c), Ut1bB:void}

# variant is subtype of class that holds union, as written
ut2a_t3u := union{Ut2aA:subtype(ut2a_t3c), Ut2aB:int}

ut2a_t3c := class:
    Ut2aV:?ut2a_t3u = false

# variant is subtype of class that holds union, in the other order
ut2b_t3c := class:
    Ut2bV:?ut2b_t3u = false

ut2b_t3u := union{Ut2bA:subtype(ut2b_t3c), Ut2bB:int}

# variant is map keyed by enum to union, as written
ut3a_t4u := union{Ut3aA:[ut3a_t4e]?ut3a_t4u, Ut3aB:int}

ut3a_t4e := enum{ut3a_x, ut3a_y}

Ut3aT4V:[ut3a_t4e]ut3a_t4u = map{}

# variant is map keyed by enum to union, in the other order
Ut3bT4V:[ut3b_t4e]ut3b_t4u = map{}

ut3b_t4e := enum{ut3b_x, ut3b_y}

ut3b_t4u := union{Ut3bA:[ut3b_t4e]?ut3b_t4u, Ut3bB:int}

# interface method over union that holds interface, as written
ut4a_t6i := interface:
    Ut4aF(Ut4aX:ut4a_t6u):?ut4a_t6u

ut4a_t6u := union{Ut4aA:ut4a_t6i, Ut4aB:int}

ut4a_t6c := class(ut4a_t6i):
    Ut4aF<override>(Ut4aX:ut4a_t6u):?ut4a_t6u = false

# interface method over union that holds interface, in the other order
ut4b_t6c := class(ut4b_t6i):
    Ut4bF<override>(Ut4bX:ut4b_t6u):?ut4b_t6u = false

ut4b_t6u := union{Ut4bA:ut4b_t6i, Ut4bB:int}

ut4b_t6i := interface:
    Ut4bF(Ut4bX:ut4b_t6u):?ut4b_t6u

# union of class and its subclass that hold union, as written
ut5a_t7b := class:
    Ut5aV:?ut5a_t7u = false

ut5a_t7d := class(ut5a_t7b):
    Ut5aW:?ut5a_t7u = false

ut5a_t7u := union{Ut5aA:ut5a_t7b, Ut5aB:ut5a_t7d}

# union of class and its subclass that hold union, in the other order
ut5b_t7u := union{Ut5bA:ut5b_t7b, Ut5bB:ut5b_t7d}

ut5b_t7d := class(ut5b_t7b):
    Ut5bW:?ut5b_t7u = false

ut5b_t7b := class:
    Ut5bV:?ut5b_t7u = false

# struct ring through union is compared, as written
ut6a_t9s := struct:
    Ut6aV:?ut6a_t9u = false

ut6a_t9u := union{Ut6aA:ut6a_t9s, Ut6aB:int}

Ut6aT9F(Ut6aX:ut6a_t9u, Ut6aY:ut6a_t9u)<decides><transacts>:ut6a_t9u = Ut6aX = Ut6aY

# struct ring through union is compared, in the other order
Ut6bT9F(Ut6bX:ut6b_t9u, Ut6bY:ut6b_t9u)<decides><transacts>:ut6b_t9u = Ut6bX = Ut6bY

ut6b_t9u := union{Ut6bA:ut6b_t9s, Ut6bB:int}

ut6b_t9s := struct:
    Ut6bV:?ut6b_t9u = false

# aliases of option and array in union ring, as written
ut7a_t10a := ?ut7a_t10u

ut7a_t10u := union{Ut7aA:ut7a_t10a, Ut7aB:ut7a_t10b}

ut7a_t10b := []ut7a_t10a

# aliases of option and array in union ring, in the other order
ut7b_t10b := []ut7b_t10a

ut7b_t10u := union{Ut7bA:ut7b_t10a, Ut7bB:ut7b_t10b}

ut7b_t10a := ?ut7b_t10u

# unions hold each other through usings, as written
Ut8aT11M := module:
    using{Ut8aT11N}
    ut8a_u<public> := union{Ut8aA:?ut8a_v, Ut8aB:int}

Ut8aT11N := module:
    using{Ut8aT11M}
    ut8a_v<public> := union{Ut8aC:?ut8a_u, Ut8aD:float}

# unions hold each other through usings, in the other order
Ut8bT11N := module:
    using{Ut8bT11M}
    ut8b_v<public> := union{Ut8bC:?ut8b_u, Ut8bD:float}

Ut8bT11M := module:
    using{Ut8bT11N}
    ut8b_u<public> := union{Ut8bA:?ut8b_v, Ut8bB:int}
