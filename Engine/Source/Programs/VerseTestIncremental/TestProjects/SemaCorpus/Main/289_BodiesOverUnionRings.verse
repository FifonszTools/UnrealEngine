# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Bodies over unions in rings, each program in two orders: nested variants made, a case inside a case, overloads called with variants, an instance made and matched, a function that recurs over a union that holds itself, a method that wraps its class, a loop over an array of unions and a comparison

# nested variants of two unions are made, as written
ub1a_b1u := union{Ub1aA:int, Ub1aB:?ub1a_b1v}

ub1a_b1v := union{Ub1aC:float, Ub1aD:?ub1a_b1u}

Ub1aB1F():ub1a_b1u = ub1a_b1u.Ub1aB(option{ub1a_b1v.Ub1aD(option{ub1a_b1u.Ub1aA(1)})})

# nested variants of two unions are made, in the other order
Ub1bB1F():ub1b_b1u = ub1b_b1u.Ub1bB(option{ub1b_b1v.Ub1bD(option{ub1b_b1u.Ub1bA(1)})})

ub1b_b1v := union{Ub1bC:float, Ub1bD:?ub1b_b1u}

ub1b_b1u := union{Ub1bA:int, Ub1bB:?ub1b_b1v}

# case over union inside case over union, as written
ub2a_b2u := union{Ub2aA:int, Ub2aB:ub2a_b2v}

ub2a_b2v := union{Ub2aC:float, Ub2aD:int}

Ub2aB2F(Ub2aX:ub2a_b2u):int = case(Ub2aX) { ub2a_b2u.Ub2aA(Ub2aI:int) => Ub2aI; ub2a_b2u.Ub2aB(Ub2aV:ub2a_b2v) => case(Ub2aV) { ub2a_b2v.Ub2aD(Ub2aJ:int) => Ub2aJ; _ => 2 } }

# case over union inside case over union, in the other order
Ub2bB2F(Ub2bX:ub2b_b2u):int = case(Ub2bX) { ub2b_b2u.Ub2bA(Ub2bI:int) => Ub2bI; ub2b_b2u.Ub2bB(Ub2bV:ub2b_b2v) => case(Ub2bV) { ub2b_b2v.Ub2bD(Ub2bJ:int) => Ub2bJ; _ => 2 } }

ub2b_b2v := union{Ub2bC:float, Ub2bD:int}

ub2b_b2u := union{Ub2bA:int, Ub2bB:ub2b_b2v}

# overloads called with variants, as written
Ub3aB3G(Ub3aX:ub3a_b3u):int = 0

Ub3aB3G(Ub3aX:ub3a_b3v):int = 1

ub3a_b3u := union{Ub3aA:int, Ub3aB:float}

ub3a_b3v := union{Ub3aC:float, Ub3aD:int}

Ub3aB3F():int = Ub3aB3G(ub3a_b3u.Ub3aA(1)) + Ub3aB3G(ub3a_b3v.Ub3aC(1.0))

# overloads called with variants, in the other order
Ub3bB3F():int = Ub3bB3G(ub3b_b3u.Ub3bA(1)) + Ub3bB3G(ub3b_b3v.Ub3bC(1.0))

ub3b_b3v := union{Ub3bC:float, Ub3bD:int}

ub3b_b3u := union{Ub3bA:int, Ub3bB:float}

Ub3bB3G(Ub3bX:ub3b_b3v):int = 1

Ub3bB3G(Ub3bX:ub3b_b3u):int = 0

# instance made and matched, as written
ub4a_b4p(ub4a_t:type) := union{Ub4aA:ub4a_t, Ub4aB:float}

Ub4aB4F(Ub4aX:int):ub4a_b4p(int) = ub4a_b4p(int).Ub4aA(Ub4aX)

Ub4aB4G(Ub4aX:ub4a_b4p(int)):int = case(Ub4aX) { ub4a_b4p(int).Ub4aA(Ub4aI:int) => Ub4aI; _ => 0 }

# instance made and matched, in the other order
Ub4bB4G(Ub4bX:ub4b_b4p(int)):int = case(Ub4bX) { ub4b_b4p(int).Ub4bA(Ub4bI:int) => Ub4bI; _ => 0 }

Ub4bB4F(Ub4bX:int):ub4b_b4p(int) = ub4b_b4p(int).Ub4bA(Ub4bX)

ub4b_b4p(ub4b_t:type) := union{Ub4bA:ub4b_t, Ub4bB:float}

# function recurs over union that holds itself, as written
ub5a_b5l := union{Ub5aNil:int, Ub5aCons:tuple(int, ub5a_b5l)}

Ub5aB5Sum(Ub5aL:ub5a_b5l):int = case(Ub5aL) { ub5a_b5l.Ub5aCons(Ub5aP:tuple(int, ub5a_b5l)) => Ub5aP(0) + Ub5aB5Sum(Ub5aP(1)); _ => 0 }

# function recurs over union that holds itself, in the other order
Ub5bB5Sum(Ub5bL:ub5b_b5l):int = case(Ub5bL) { ub5b_b5l.Ub5bCons(Ub5bP:tuple(int, ub5b_b5l)) => Ub5bP(0) + Ub5bB5Sum(Ub5bP(1)); _ => 0 }

ub5b_b5l := union{Ub5bNil:int, Ub5bCons:tuple(int, ub5b_b5l)}

# method wraps its class in union, as written
ub6a_b6c := class:
    Ub6aWrap():ub6a_b6u = ub6a_b6u.Ub6aA(Self)

ub6a_b6u := union{Ub6aA:ub6a_b6c, Ub6aB:int}

# method wraps its class in union, in the other order
ub6b_b6u := union{Ub6bA:ub6b_b6c, Ub6bB:int}

ub6b_b6c := class:
    Ub6bWrap():ub6b_b6u = ub6b_b6u.Ub6bA(Self)

# loop over array of unions, as written
ub7a_b7u := union{Ub7aA:int, Ub7aB:float}

Ub7aB7F(Ub7aXs:[]ub7a_b7u):int =
    var Ub7aN:int = 0
    for (Ub7aX : Ub7aXs):
        set Ub7aN += case(Ub7aX) { ub7a_b7u.Ub7aA(Ub7aI:int) => Ub7aI; _ => 0 }
    Ub7aN

# loop over array of unions, in the other order
Ub7bB7F(Ub7bXs:[]ub7b_b7u):int =
    var Ub7bN:int = 0
    for (Ub7bX : Ub7bXs):
        set Ub7bN += case(Ub7bX) { ub7b_b7u.Ub7bA(Ub7bI:int) => Ub7bI; _ => 0 }
    Ub7bN

ub7b_b7u := union{Ub7bA:int, Ub7bB:float}

# union ring compared in condition, as written
ub8a_b8u := union{Ub8aA:int, Ub8aB:?ub8a_b8u}

Ub8aB8F(Ub8aX:ub8a_b8u, Ub8aY:ub8a_b8u):int = if (Ub8aX = Ub8aY) then 1 else 0

# union ring compared in condition, in the other order
Ub8bB8F(Ub8bX:ub8b_b8u, Ub8bY:ub8b_b8u):int = if (Ub8bX = Ub8bY) then 1 else 0

ub8b_b8u := union{Ub8bA:int, Ub8bB:?ub8b_b8u}
