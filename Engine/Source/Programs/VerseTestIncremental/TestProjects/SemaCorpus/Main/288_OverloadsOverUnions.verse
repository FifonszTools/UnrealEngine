# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Functions, methods and extension methods of one name over unions that hold each other, a union and its payload, and a union and a class it holds, each in two orders

# overloads over two unions that hold each other, as written
Uo1aV1F(Uo1aX:uo1a_v1u):int = 0

Uo1aV1F(Uo1aX:uo1a_v1v):int = 1

uo1a_v1u := union{Uo1aA:int, Uo1aB:?uo1a_v1v}

uo1a_v1v := union{Uo1aC:float, Uo1aD:?uo1a_v1u}

# overloads over two unions that hold each other, in the other order
uo1b_v1v := union{Uo1bC:float, Uo1bD:?uo1b_v1u}

uo1b_v1u := union{Uo1bA:int, Uo1bB:?uo1b_v1v}

Uo1bV1F(Uo1bX:uo1b_v1v):int = 1

Uo1bV1F(Uo1bX:uo1b_v1u):int = 0

# overloads over union and its payload, as written
Uo2aV2F(Uo2aX:uo2a_v2u):int = 0

Uo2aV2F(Uo2aX:int):int = 1

uo2a_v2u := union{Uo2aA:int, Uo2aB:float}

# overloads over union and its payload, in the other order
uo2b_v2u := union{Uo2bA:int, Uo2bB:float}

Uo2bV2F(Uo2bX:int):int = 1

Uo2bV2F(Uo2bX:uo2b_v2u):int = 0

# extension method on union that holds itself, as written
(Uo3aX:uo3a_v5u).Uo3aSize():int = 0

uo3a_v5u := union{Uo3aA:int, Uo3aB:[]uo3a_v5u}

Uo3aV5G(Uo3aX:uo3a_v5u):int = Uo3aX.Uo3aSize()

# extension method on union that holds itself, in the other order
Uo3bV5G(Uo3bX:uo3b_v5u):int = Uo3bX.Uo3bSize()

uo3b_v5u := union{Uo3bA:int, Uo3bB:[]uo3b_v5u}

(Uo3bX:uo3b_v5u).Uo3bSize():int = 0

# extension methods of one name on two unions, as written
(Uo4aX:uo4a_v6u).Uo4aTag():int = 0

(Uo4aX:uo4a_v6v).Uo4aTag():int = 1

uo4a_v6u := union{Uo4aA:int, Uo4aB:void}

uo4a_v6v := union{Uo4aA:float, Uo4aB:void}

# extension methods of one name on two unions, in the other order
uo4b_v6v := union{Uo4bA:float, Uo4bB:void}

uo4b_v6u := union{Uo4bA:int, Uo4bB:void}

(Uo4bX:uo4b_v6v).Uo4bTag():int = 1

(Uo4bX:uo4b_v6u).Uo4bTag():int = 0

# methods overloaded over unions that hold the class, as written
uo5a_v8c := class:
    Uo5aM(Uo5aX:uo5a_v8u):int = 0
    Uo5aM(Uo5aX:uo5a_v8v):int = 1

uo5a_v8u := union{Uo5aA:uo5a_v8c, Uo5aB:int}

uo5a_v8v := union{Uo5aA:uo5a_v8c, Uo5aB:float}

# methods overloaded over unions that hold the class, in the other order
uo5b_v8v := union{Uo5bA:uo5b_v8c, Uo5bB:float}

uo5b_v8u := union{Uo5bA:uo5b_v8c, Uo5bB:int}

uo5b_v8c := class:
    Uo5bM(Uo5bX:uo5b_v8u):int = 0
    Uo5bM(Uo5bX:uo5b_v8v):int = 1

# overloads over union and class it holds, as written
Uo6aV11F(Uo6aX:uo6a_v11u):int = 0

Uo6aV11F(Uo6aX:uo6a_v11c):int = 1

uo6a_v11u := union{Uo6aA:uo6a_v11c, Uo6aB:int}

uo6a_v11c := class:
    Uo6aV:?uo6a_v11u = false

# overloads over union and class it holds, in the other order
uo6b_v11c := class:
    Uo6bV:?uo6b_v11u = false

uo6b_v11u := union{Uo6bA:uo6b_v11c, Uo6bB:int}

Uo6bV11F(Uo6bX:uo6b_v11c):int = 1

Uo6bV11F(Uo6bX:uo6b_v11u):int = 0
