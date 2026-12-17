# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Parametric unions, each program in two orders: one that holds an instance of another over its second parameter, a parameter bounded by an interface given a class written later, an instance as the argument of an instance, parameters as the key and the value of payloads, one that holds an instance of a parametric class, a parametric function that makes an instance, a parametric alias of a parametric union, and an instance over a sub class given where the instance over its super class is taken

# parametric union holds instance of another over its second parameter, as written
pu1a_p1p(pu1a_t:type, pu1a_u:type) := union{Pu1aA:pu1a_t, Pu1aB:pu1a_p1q(pu1a_u)}

pu1a_p1q(pu1a_t:type) := union{Pu1aC:pu1a_t, Pu1aD:int}

Pu1aP1X:?pu1a_p1p(int, float) = false

# parametric union holds instance of another over its second parameter, in the other order
Pu1bP1X:?pu1b_p1p(int, float) = false

pu1b_p1q(pu1b_t:type) := union{Pu1bC:pu1b_t, Pu1bD:int}

pu1b_p1p(pu1b_t:type, pu1b_u:type) := union{Pu1bA:pu1b_t, Pu1bB:pu1b_p1q(pu1b_u)}

# parameter bounded by interface given class written later, as written
pu2a_p3p(pu2a_t:subtype(pu2a_p3i)) := union{Pu2aA:pu2a_t, Pu2aB:int}

Pu2aP3X:?pu2a_p3p(pu2a_p3c) = false

pu2a_p3i := interface{}

pu2a_p3c := class(pu2a_p3i){}

# parameter bounded by interface given class written later, in the other order
pu2b_p3c := class(pu2b_p3i){}

pu2b_p3i := interface{}

Pu2bP3X:?pu2b_p3p(pu2b_p3c) = false

pu2b_p3p(pu2b_t:subtype(pu2b_p3i)) := union{Pu2bA:pu2b_t, Pu2bB:int}

# instance as argument of instance, as written
pu3a_p5p(pu3a_t:type) := union{Pu3aA:pu3a_t, Pu3aB:int}

Pu3aP5X:?pu3a_p5p(pu3a_p5p(int)) = false

Pu3aP5F(Pu3aX:pu3a_p5p(pu3a_p5p(int))):int = case(Pu3aX) { pu3a_p5p(pu3a_p5p(int)).Pu3aA(Pu3aY:pu3a_p5p(int)) => 1; _ => 0 }

# instance as argument of instance, in the other order
Pu3bP5F(Pu3bX:pu3b_p5p(pu3b_p5p(int))):int = case(Pu3bX) { pu3b_p5p(pu3b_p5p(int)).Pu3bA(Pu3bY:pu3b_p5p(int)) => 1; _ => 0 }

Pu3bP5X:?pu3b_p5p(pu3b_p5p(int)) = false

pu3b_p5p(pu3b_t:type) := union{Pu3bA:pu3b_t, Pu3bB:int}

# parameters as key and value of payloads, as written
pu4a_p6p(pu4a_k:subtype(comparable), pu4a_v:type) := union{Pu4aA:[pu4a_k]pu4a_v, Pu4aB:[]pu4a_v}

Pu4aP6X:?pu4a_p6p(int, float) = false

pu4a_p6e := enum{pu4a_x, pu4a_y}

Pu4aP6Y:?pu4a_p6p(pu4a_p6e, pu4a_p6e) = false

# parameters as key and value of payloads, in the other order
Pu4bP6Y:?pu4b_p6p(pu4b_p6e, pu4b_p6e) = false

pu4b_p6e := enum{pu4b_x, pu4b_y}

Pu4bP6X:?pu4b_p6p(int, float) = false

pu4b_p6p(pu4b_k:subtype(comparable), pu4b_v:type) := union{Pu4bA:[pu4b_k]pu4b_v, Pu4bB:[]pu4b_v}

# parametric union holds instance of parametric class, as written
pu5a_p7c(pu5a_t:type) := class:
    Pu5aV:?pu5a_t = false

pu5a_p7p(pu5a_t:type) := union{Pu5aA:pu5a_p7c(pu5a_t), Pu5aB:int}

Pu5aP7X:?pu5a_p7p(float) = false

# parametric union holds instance of parametric class, in the other order
Pu5bP7X:?pu5b_p7p(float) = false

pu5b_p7p(pu5b_t:type) := union{Pu5bA:pu5b_p7c(pu5b_t), Pu5bB:int}

pu5b_p7c(pu5b_t:type) := class:
    Pu5bV:?pu5b_t = false

# parametric function makes instance, as written
pu6a_p8p(pu6a_t:type) := union{Pu6aA:pu6a_t, Pu6aB:int}

Pu6aP8F(Pu6aX:pu6a_t where pu6a_t:type):pu6a_p8p(pu6a_t) = pu6a_p8p(pu6a_t).Pu6aA(Pu6aX)

Pu6aP8G():pu6a_p8p(int) = Pu6aP8F(1)

# parametric function makes instance, in the other order
Pu6bP8G():pu6b_p8p(int) = Pu6bP8F(1)

Pu6bP8F(Pu6bX:pu6b_t where pu6b_t:type):pu6b_p8p(pu6b_t) = pu6b_p8p(pu6b_t).Pu6bA(Pu6bX)

pu6b_p8p(pu6b_t:type) := union{Pu6bA:pu6b_t, Pu6bB:int}

# parametric alias of parametric union, as written
pu7a_p10p(pu7a_t:type) := union{Pu7aA:pu7a_t, Pu7aB:int}

pu7a_p10a(pu7a_t:type) := pu7a_p10p(pu7a_t)

Pu7aP10X:?pu7a_p10a(int) = false

# parametric alias of parametric union, in the other order
Pu7bP10X:?pu7b_p10a(int) = false

pu7b_p10a(pu7b_t:type) := pu7b_p10p(pu7b_t)

pu7b_p10p(pu7b_t:type) := union{Pu7bA:pu7b_t, Pu7bB:int}

# instance over class whose sub class is given, as written
pu8a_p11p(pu8a_t:type) := union{Pu8aA:pu8a_t, Pu8aB:int}

pu8a_p11c := class{}

pu8a_p11d := class(pu8a_p11c){}

Pu8aP11F(Pu8aX:pu8a_p11p(pu8a_p11c)):int = 0

Pu8aP11G(Pu8aY:pu8a_p11p(pu8a_p11d)):int = Pu8aP11F(Pu8aY)

# instance over class whose sub class is given, in the other order
Pu8bP11G(Pu8bY:pu8b_p11p(pu8b_p11d)):int = Pu8bP11F(Pu8bY)

Pu8bP11F(Pu8bX:pu8b_p11p(pu8b_p11c)):int = 0

pu8b_p11d := class(pu8b_p11c){}

pu8b_p11c := class{}

pu8b_p11p(pu8b_t:type) := union{Pu8bA:pu8b_t, Pu8bB:int}
