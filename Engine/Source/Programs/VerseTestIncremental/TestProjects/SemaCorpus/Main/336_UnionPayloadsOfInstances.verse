# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Unions whose payload is an instance of a parametric class, with case arms that bind the payload and variants made of values: the forms that are valid on both sides.

# The payload an instance over int
upi_n2 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_u0 := union{upi_B : upi_p0(int), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0(int)) => 1
            upi_u0.upi_N() => 0

# The payload the class itself
upi_n4 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>(upi_p0(upi_c)){}
    upi_u0 := union{upi_B : upi_c, upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_c) => 1
            upi_u0.upi_N() => 0

# The base holds nothing of its parameter
upi_n5 := module:
    upi_p0(t:type) := class<unique>{}
    upi_c := class<unique>(upi_p0(upi_c)){}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0(upi_c)) => 1
            upi_u0.upi_N() => 0

# The variant made of a value of the instance
upi_n8 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>(upi_p0(upi_c)){}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_G(upi_X:upi_p0(upi_c)):upi_u0 = upi_u0.upi_B(upi_X)

# The union alone
upi_n9 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>(upi_p0(upi_c)){}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}

# The base holds nothing of its parameter, the variant made of a value of the class
upi_n10 := module:
    upi_p0(t:type) := class<unique>{}
    upi_c := class<unique>(upi_p0(upi_c)){}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_G(upi_X:upi_c):upi_u0 = upi_u0.upi_B(upi_X)

# The class inherits the instance over int: a subtype with no ring
upi_n14 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>(upi_p0(int)){}
    upi_u0 := union{upi_B : upi_p0(int), upi_N : void}
    upi_G(upi_X:upi_c):upi_u0 = upi_u0.upi_B(upi_X)
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0(int)) => 1
            upi_u0.upi_N() => 0

# A parametric union over the class
upi_n16 := module:
    upi_p0(t:type) := class{upi_V:?t = false}
    upi_c := class(upi_p0(upi_c)){}
    upi_v0(t:type) := union{upi_Some : t, upi_None : void}
    upi_G(upi_X:upi_c):upi_v0(upi_c) = upi_v0(upi_c).upi_Some(upi_X)

# A function over the instance called with the class
upi_n17 := module:
    upi_p0(t:type) := class{upi_V:?t = false}
    upi_c := class(upi_p0(upi_c)){}
    upi_H(upi_X:upi_p0(upi_c)):int = 1
    upi_G(upi_X:upi_c):int = upi_H(upi_X)

# An archetype member of the instance given the class
upi_n18 := module:
    upi_p0(t:type) := class{upi_V:?t = false}
    upi_c := class(upi_p0(upi_c)){}
    upi_h := class{upi_W:upi_p0(upi_c)}
    upi_G(upi_X:upi_c):upi_h = upi_h{upi_W := upi_X}

# The argument is an enum
upi_m3 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_e := enum{upi_A, upi_B}
    upi_u0 := union{upi_B : upi_p0(upi_e), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0(upi_e)) => 1
            upi_u0.upi_N() => 0

# The argument is a struct
upi_m4 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_s := struct{upi_X:int = 0}
    upi_u0 := union{upi_B : upi_p0(upi_s), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0(upi_s)) => 1
            upi_u0.upi_N() => 0

# The argument is an array of int
upi_m5 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_u0 := union{upi_B : upi_p0([]int), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0([]int)) => 1
            upi_u0.upi_N() => 0

# The payload an option of the class
upi_m8 := module:
    upi_c := class<unique>{}
    upi_u0 := union{upi_B : ?upi_c, upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : ?upi_c) => 1
            upi_u0.upi_N() => 0

# The payload a tuple of the class and int
upi_m9 := module:
    upi_c := class<unique>{}
    upi_u0 := union{upi_B : tuple(upi_c, int), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : tuple(upi_c, int)) => 1
            upi_u0.upi_N() => 0

# The variant made of a value of the instance over a class that does not inherit it
upi_m10 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>{}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_G(upi_X:upi_p0(upi_c)):upi_u0 = upi_u0.upi_B(upi_X)

# The variant made of a local of the instance
upi_m11 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>{}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_G(upi_X:upi_p0(upi_c)):upi_u0 =
        upi_Y:upi_p0(upi_c) = upi_X
        upi_u0.upi_B(upi_Y)

# The variant made of an archetype of the instance
upi_m12 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>{}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_G():upi_u0 = upi_u0.upi_B(upi_p0(upi_c){})

# The variant made of a value of a class that inherits the instance over another class
upi_m13 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_c := class<unique>{}
    upi_d := class<unique>(upi_p0(upi_c)){}
    upi_u0 := union{upi_B : upi_p0(upi_c), upi_N : void}
    upi_G(upi_X:upi_d):upi_u0 = upi_u0.upi_B(upi_X)

# The argument is an interface
upi_m14 := module:
    upi_p0(t:type) := class<unique>{upi_V:?t = false}
    upi_i := interface{}
    upi_u0 := union{upi_B : upi_p0(upi_i), upi_N : void}
    upi_F(upi_X:upi_u0):int =
        case (upi_X):
            upi_u0.upi_B(upi_Z : upi_p0(upi_i)) => 1
            upi_u0.upi_N() => 0
