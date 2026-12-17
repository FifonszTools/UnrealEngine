# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attribute classes that hold a union, on what the union is made of, each program in two orders of its definitions: on a member typed by an instance of a parametric union of its class, on a function over a ring of unions, on an enumeration, an interface and a struct that are payloads of the union, and on the module the union is in

# attribute on member typed by instance of class, as written
@attribscope_data
aok1a_q2a := class<computes>(attribute):
    Aok1aW<public>:?aok1a_q2p(int) = false

aok1a_q2p(aok1a_t:type) := union{Aok1aA:aok1a_t, Aok1aB:void}

aok1a_q2c := class:
    @aok1a_q2a
    Aok1aM:?aok1a_q2p(aok1a_q2c) = false

# attribute on member typed by instance of class, in the other order
aok1b_q2c := class:
    @aok1b_q2a
    Aok1bM:?aok1b_q2p(aok1b_q2c) = false

aok1b_q2p(aok1b_t:type) := union{Aok1bA:aok1b_t, Aok1bB:void}

@attribscope_data
aok1b_q2a := class<computes>(attribute):
    Aok1bW<public>:?aok1b_q2p(int) = false

# attribute on function over union ring, as written
@attribscope_function
aok2a_q3a := class<computes>(attribute):
    Aok2aW<public>:?aok2a_q3u = false

aok2a_q3u := union{Aok2aA:int, Aok2aB:?aok2a_q3v}

aok2a_q3v := union{Aok2aC:?aok2a_q3u}

@aok2a_q3a
Aok2aQ3F(Aok2aX:aok2a_q3u):?aok2a_q3v = false

# attribute on function over union ring, in the other order
@aok2b_q3a
Aok2bQ3F(Aok2bX:aok2b_q3u):?aok2b_q3v = false

aok2b_q3v := union{Aok2bC:?aok2b_q3u}

aok2b_q3u := union{Aok2bA:int, Aok2bB:?aok2b_q3v}

@attribscope_function
aok2b_q3a := class<computes>(attribute):
    Aok2bW<public>:?aok2b_q3u = false

# attribute on enum in union it holds, as written
@attribscope_enum
aok3a_q4a := class<computes>(attribute):
    Aok3aW<public>:?aok3a_q4u = false

@aok3a_q4a
aok3a_q4e := enum{aok3a_x, aok3a_y}

aok3a_q4u := union{Aok3aA:aok3a_q4e, Aok3aB:int}

# attribute on enum in union it holds, in the other order
aok3b_q4u := union{Aok3bA:aok3b_q4e, Aok3bB:int}

@aok3b_q4a
aok3b_q4e := enum{aok3b_x, aok3b_y}

@attribscope_enum
aok3b_q4a := class<computes>(attribute):
    Aok3bW<public>:?aok3b_q4u = false

# attribute on interface in union it holds, as written
@attribscope_interface
aok4a_q5a := class<computes>(attribute):
    Aok4aW<public>:?aok4a_q5u = false

@aok4a_q5a
aok4a_q5i := interface{}

aok4a_q5u := union{Aok4aA:aok4a_q5i, Aok4aB:int}

# attribute on interface in union it holds, in the other order
aok4b_q5u := union{Aok4bA:aok4b_q5i, Aok4bB:int}

@aok4b_q5a
aok4b_q5i := interface{}

@attribscope_interface
aok4b_q5a := class<computes>(attribute):
    Aok4bW<public>:?aok4b_q5u = false

# attribute on struct in union it holds, as written
@attribscope_struct
aok5a_q7a := class<computes>(attribute):
    Aok5aW<public>:?aok5a_q7u = false

@aok5a_q7a
aok5a_q7s := struct{}

aok5a_q7u := union{Aok5aA:aok5a_q7s, Aok5aB:int}

# attribute on struct in union it holds, in the other order
aok5b_q7u := union{Aok5bA:aok5b_q7s, Aok5bB:int}

@aok5b_q7a
aok5b_q7s := struct{}

@attribscope_struct
aok5b_q7a := class<computes>(attribute):
    Aok5bW<public>:?aok5b_q7u = false

# attribute on module of union it holds, as written
@attribscope_module
aok6a_q6a := class<computes>(attribute):
    Aok6aW<public>:?Aok6aQ6M.aok6a_q6u = false

@aok6a_q6a
Aok6aQ6M := module:
    aok6a_q6u<public> := union{Aok6aA:int, Aok6aB:float}

# attribute on module of union it holds, in the other order
@aok6b_q6a
Aok6bQ6M := module:
    aok6b_q6u<public> := union{Aok6bA:int, Aok6bB:float}

@attribscope_module
aok6b_q6a := class<computes>(attribute):
    Aok6bW<public>:?Aok6bQ6M.aok6b_q6u = false
