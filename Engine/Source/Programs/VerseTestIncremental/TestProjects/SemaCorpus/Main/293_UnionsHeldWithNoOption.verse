# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Unions that hold themselves, each other and structs with no option between, each program in two orders: a union that is its own payload, two unions that are payloads of each other, a struct with a member of a union that holds the struct, alone, under an option and in a tuple, and a struct with a member of an instance of a parametric union over the struct

# union holds itself directly, as written
uh1a_h1u := union{Uh1aA:int, Uh1aB:uh1a_h1u}

Uh1aH1X:?uh1a_h1u = false

# union holds itself directly, in the other order
Uh1bH1X:?uh1b_h1u = false

uh1b_h1u := union{Uh1bA:int, Uh1bB:uh1b_h1u}

# union with one variant that is itself, as written
uh2a_h2u := union{Uh2aA:uh2a_h2u}

Uh2aH2X:?uh2a_h2u = false

# union with one variant that is itself, in the other order
Uh2bH2X:?uh2b_h2u = false

uh2b_h2u := union{Uh2bA:uh2b_h2u}

# two unions hold each other directly, as written
uh3a_h3u := union{Uh3aA:uh3a_h3v, Uh3aB:int}

uh3a_h3v := union{Uh3aC:uh3a_h3u, Uh3aD:float}

# two unions hold each other directly, in the other order
uh3b_h3v := union{Uh3bC:uh3b_h3u, Uh3bD:float}

uh3b_h3u := union{Uh3bA:uh3b_h3v, Uh3bB:int}

# struct holds union that holds struct, as written
uh4a_h4s := struct:
    Uh4aV:uh4a_h4u = uh4a_h4u.Uh4aB(0)

uh4a_h4u := union{Uh4aA:uh4a_h4s, Uh4aB:int}

# struct holds union that holds struct, in the other order
uh4b_h4u := union{Uh4bA:uh4b_h4s, Uh4bB:int}

uh4b_h4s := struct:
    Uh4bV:uh4b_h4u = uh4b_h4u.Uh4bB(0)

# struct holds union that holds option of struct, as written
uh5a_h5s := struct:
    Uh5aV:uh5a_h5u = uh5a_h5u.Uh5aB(0)

uh5a_h5u := union{Uh5aA:?uh5a_h5s, Uh5aB:int}

# struct holds union that holds option of struct, in the other order
uh5b_h5u := union{Uh5bA:?uh5b_h5s, Uh5bB:int}

uh5b_h5s := struct:
    Uh5bV:uh5b_h5u = uh5b_h5u.Uh5bB(0)

# struct in tuple in union in struct, as written
uh6a_h6s := struct:
    Uh6aV:?uh6a_h6u = false

uh6a_h6u := union{Uh6aA:tuple(uh6a_h6s, int), Uh6aB:int}

uh6a_h6t := struct:
    Uh6aW:uh6a_h6u = uh6a_h6u.Uh6aB(0)

# struct in tuple in union in struct, in the other order
uh6b_h6t := struct:
    Uh6bW:uh6b_h6u = uh6b_h6u.Uh6bB(0)

uh6b_h6u := union{Uh6bA:tuple(uh6b_h6s, int), Uh6bB:int}

uh6b_h6s := struct:
    Uh6bV:?uh6b_h6u = false

# struct holds instance over itself, as written
uh7a_h9p(uh7a_t:type) := union{Uh7aA:uh7a_t, Uh7aB:int}

uh7a_h9s := struct:
    Uh7aV:uh7a_h9p(uh7a_h9s) = uh7a_h9p(uh7a_h9s).Uh7aB(0)

# struct holds instance over itself, in the other order
uh7b_h9s := struct:
    Uh7bV:uh7b_h9p(uh7b_h9s) = uh7b_h9p(uh7b_h9s).Uh7bB(0)

uh7b_h9p(uh7b_t:type) := union{Uh7bA:uh7b_t, Uh7bB:int}
