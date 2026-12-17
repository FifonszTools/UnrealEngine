# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions in rings through an alias, a default and a class hierarchy, each program in two orders of its definitions: an alias of an option of a union in the union's payload; a case over a union with a tuple payload that holds it; a union of a base class and a derived class that holds the union, with a case that gives each back as the base; a class whose default is a variant of a union that holds the class; data of a module typed by a union whose class reads the data; and a union in a map keyed by an enumeration that its own payloads are keyed by

# alias of option of union in its payload, as written
uad1a_y1t := ?uad1a_y1u

uad1a_y1u := union{Uad1aA:uad1a_y1t, Uad1aB:int}

Uad1aY1D:uad1a_y1t = false

# alias of option of union in its payload, in the other order
Uad1bY1D:uad1b_y1t = false

uad1b_y1u := union{Uad1bA:uad1b_y1t, Uad1bB:int}

uad1b_y1t := ?uad1b_y1u

# case over union with tuple payload, as written
uad2a_y2bu := union{Uad2aA:tuple(int, ?uad2a_y2bu), Uad2aC:[]uad2a_y2bu}

Uad2aY2bF(Uad2aX:uad2a_y2bu):int = case(Uad2aX) { uad2a_y2bu.Uad2aA(Uad2aT:tuple(int, ?uad2a_y2bu)) => Uad2aT(0); _ => 0 }

# case over union with tuple payload, in the other order
Uad2bY2bF(Uad2bX:uad2b_y2bu):int = case(Uad2bX) { uad2b_y2bu.Uad2bA(Uad2bT:tuple(int, ?uad2b_y2bu)) => Uad2bT(0); _ => 0 }

uad2b_y2bu := union{Uad2bA:tuple(int, ?uad2b_y2bu), Uad2bC:[]uad2b_y2bu}

# union of base and derived class that holds it, as written
uad3a_y3u := union{Uad3aA:uad3a_y3b, Uad3aB:uad3a_y3d}

uad3a_y3d := class<unique>(uad3a_y3b):
    Uad3aU:?uad3a_y3u = false

uad3a_y3b := class<unique>{}

Uad3aY3F(Uad3aX:uad3a_y3u):uad3a_y3b = case(Uad3aX) { uad3a_y3u.Uad3aA(Uad3aY:uad3a_y3b) => Uad3aY; uad3a_y3u.Uad3aB(Uad3aZ:uad3a_y3d) => Uad3aZ }

# union of base and derived class that holds it, in the other order
Uad3bY3F(Uad3bX:uad3b_y3u):uad3b_y3b = case(Uad3bX) { uad3b_y3u.Uad3bA(Uad3bY:uad3b_y3b) => Uad3bY; uad3b_y3u.Uad3bB(Uad3bZ:uad3b_y3d) => Uad3bZ }

uad3b_y3b := class<unique>{}

uad3b_y3d := class<unique>(uad3b_y3b):
    Uad3bU:?uad3b_y3u = false

uad3b_y3u := union{Uad3bA:uad3b_y3b, Uad3bB:uad3b_y3d}

# class default constructs variant of union that holds class, as written
uad4a_y5c := class:
    Uad4aV:uad4a_y5u = uad4a_y5u.Uad4aB()

uad4a_y5u := union{Uad4aA:uad4a_y5c, Uad4aB:void}

Uad4aY5F():uad4a_y5u = uad4a_y5u.Uad4aA(uad4a_y5c{})

# class default constructs variant of union that holds class, in the other order
Uad4bY5F():uad4b_y5u = uad4b_y5u.Uad4bA(uad4b_y5c{})

uad4b_y5u := union{Uad4bA:uad4b_y5c, Uad4bB:void}

uad4b_y5c := class:
    Uad4bV:uad4b_y5u = uad4b_y5u.Uad4bB()

# union ring through data type of module, as written
Uad5aY8D:?uad5a_y8u = false

uad5a_y8u := union{Uad5aA:uad5a_y8c, Uad5aB:int}

uad5a_y8c := class:
    Uad5aV:?uad5a_y8u = Uad5aY8D

# union ring through data type of module, in the other order
uad5b_y8c := class:
    Uad5bV:?uad5b_y8u = Uad5bY8D

uad5b_y8u := union{Uad5bA:uad5b_y8c, Uad5bB:int}

Uad5bY8D:?uad5b_y8u = false

# union in enum keyed map and array of ring, as written
uad6a_y10e := enum{uad6a_a, uad6a_b}

Uad6aY10M:[uad6a_y10e]uad6a_y10u = map{}

uad6a_y10u := union{Uad6aA:[uad6a_y10e]?uad6a_y10u, Uad6aB:[]uad6a_y10v}

uad6a_y10v := union{Uad6aC:uad6a_y10e, Uad6aD:?uad6a_y10u}

# union in enum keyed map and array of ring, in the other order
uad6b_y10v := union{Uad6bC:uad6b_y10e, Uad6bD:?uad6b_y10u}

uad6b_y10u := union{Uad6bA:[uad6b_y10e]?uad6b_y10u, Uad6bB:[]uad6b_y10v}

Uad6bY10M:[uad6b_y10e]uad6b_y10u = map{}

uad6b_y10e := enum{uad6b_a, uad6b_b}
