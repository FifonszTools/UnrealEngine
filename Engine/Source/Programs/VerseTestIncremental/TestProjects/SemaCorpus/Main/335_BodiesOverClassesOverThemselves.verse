# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Bodies over a class that inherits an instance of a parametric class or interface over itself: members read through the instance, archetypes, for with filters, case over unions, overloads, tuples and set.

# A body over a class that inherits an instance of a parametric type over itself
bos_s1 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):?bos_c = bos_X.bos_V
    bos_G(bos_X:bos_c):bos_c = bos_c{bos_V := option{bos_X}}

# A body over a class that inherits an instance of a parametric type over itself
bos_s2 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:[]bos_c):[]bos_c = for (bos_Z : bos_X, bos_Y := bos_Z.bos_V?) { bos_Y }

# A body over a class that inherits an instance of a parametric type over itself
bos_s3 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):bos_c = if (bos_Y := bos_X.bos_V?.bos_V?) then bos_Y else bos_X

# A body over a class that inherits an instance of a parametric type over itself
bos_s5 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_d := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c, bos_Y:bos_d, bos_B:logic):bos_p0(bos_c) = if (bos_B?) then bos_X else bos_Y

# A body over a class that inherits an instance of a parametric type over itself
bos_s6 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_d := class(bos_c){}
    bos_F(bos_X:bos_c, bos_Y:bos_d, bos_B:logic):bos_c = if (bos_B?) then bos_X else bos_Y
    bos_G(bos_X:[]bos_c, bos_Y:[]bos_d):[]bos_c = bos_X + bos_Y

# A body over a class that inherits an instance of a parametric type over itself
bos_s7 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_u0 := union{bos_A : bos_c, bos_B : bos_p0(bos_c), bos_N : void}
    bos_M(bos_X:bos_c):bos_u0 = bos_u0.bos_A(bos_X)

# A body over a class that inherits an instance of a parametric type over itself
bos_s8 := module:
    bos_p0(t:type) := class{bos_V:?t = false, bos_M(bos_X:t):t = bos_X}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):bos_c = bos_X.bos_M(bos_X).bos_M(bos_X)

# A body over a class that inherits an instance of a parametric type over itself
bos_s9 := module:
    bos_p0(t:type) := class{bos_V:?t = false, bos_M(bos_X:t):t = bos_X}
    bos_c := class(bos_p0(bos_c)){bos_M<override>(bos_X:bos_c):bos_c = bos_X}
    bos_F(bos_X:bos_p0(bos_c), bos_Y:bos_c):bos_c = bos_X.bos_M(bos_Y)

# A body over a class that inherits an instance of a parametric type over itself
bos_s10 := module:
    bos_q0(t:type) := interface{bos_M(bos_X:t):t}
    bos_c := class(bos_q0(bos_c)){bos_M<override>(bos_X:bos_c):bos_c = bos_X}
    bos_F(bos_X:bos_q0(bos_c), bos_Y:bos_c):bos_c = bos_X.bos_M(bos_Y)
    bos_G(bos_X:[]bos_q0(bos_c), bos_Y:bos_c):[]bos_c = for (bos_Z : bos_X) { bos_Z.bos_M(bos_Y) }

# A body over a class that inherits an instance of a parametric type over itself
bos_s11 := module:
    bos_q0(t:type) := interface{bos_M(bos_X:t):t}
    bos_c := class(bos_q0(bos_c)){bos_M<override>(bos_X:bos_c):bos_c = bos_X}
    bos_O(bos_X:bos_c):int = 1
    bos_O(bos_X:int):int = 2
    bos_F(bos_X:bos_c):int = bos_O(bos_X) + bos_O(1)

# A body over a class that inherits an instance of a parametric type over itself
bos_s15 := module:
    bos_q0(t:type) := interface{bos_M(bos_X:t):t}
    bos_c := class(bos_q0(bos_c)){bos_M<override>(bos_X:bos_c):bos_c = bos_X}
    bos_d := class(bos_c){}
    bos_F(bos_X:bos_c, bos_Y:bos_d):[]bos_c = array{bos_X, bos_Y}
    bos_G(bos_X:bos_c, bos_Y:bos_d):[]bos_q0(bos_c) = array{bos_X, bos_Y}

# A body over a class that inherits an instance of a parametric type over itself
bos_s17 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):tuple(bos_c, ?bos_c) = (bos_X, bos_X.bos_V)
    bos_G(bos_X:bos_c):?bos_c = bos_F(bos_X)(1)

# A body over a class that inherits an instance of a parametric type over itself
bos_s18 := module:
    bos_p0(t:type) := class{var bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c, bos_Y:bos_c)<transacts>:void = set bos_X.bos_V = option{bos_Y}

# A body over a class that inherits an instance of a parametric type over itself
bos_s19 := module:
    bos_q0(t:type) := interface{bos_M(bos_X:t):t}
    bos_c := class<unique>(bos_q0(bos_c)){bos_M<override>(bos_X:bos_c):bos_c = bos_X}
    bos_u0 := union{bos_A : bos_c, bos_B : int, bos_N : void}
    bos_F(bos_X:bos_u0):int =
        case (bos_X):
            bos_u0.bos_A(bos_Y : bos_c) => 1
            bos_u0.bos_B(bos_Z : int) => bos_Z
            bos_u0.bos_N() => 0

# A body over a class that inherits an instance of a parametric type over itself
bos_s23 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:[]bos_c, bos_Y:[]bos_p0(bos_c)):[]bos_p0(bos_c) = for (bos_A : bos_X, bos_B : bos_Y, bos_C := bos_A.bos_V?) { if (bos_C.bos_V?) then bos_A else bos_B }

# A body over a class that inherits an instance of a parametric type over itself
bos_s24 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_O(bos_X:bos_p0(bos_c)):int = 1
    bos_O(bos_X:bos_p0(int)):int = 2
    bos_F(bos_X:bos_c, bos_Y:bos_p0(int)):int = bos_O(bos_X) + bos_O(bos_Y)

# A body over a class that inherits an instance of a parametric type over itself
bos_s25 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_O(bos_X:bos_p0(bos_c)):int = 1
    bos_O(bos_X:[]bos_p0(bos_c)):int = 2
    bos_F(bos_X:bos_c):int = bos_O(bos_X) + bos_O(array{bos_X})

# A body over a class that inherits an instance of a parametric type over itself
bos_s26 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_O(bos_X:bos_c, bos_Y:int):int = 1
    bos_O(bos_X:bos_p0(bos_c)):int = 2
    bos_F(bos_X:bos_c):int = bos_O(bos_X) + bos_O(bos_X, 1)

# A body over a class that inherits an instance of a parametric type over itself
bos_s27 := module:
    bos_q0(t:type) := interface{bos_M(bos_X:t):t}
    bos_q1(t:type) := interface(bos_q0(t)){}
    bos_c := class(bos_q1(bos_c)){bos_M<override>(bos_X:bos_c):bos_c = bos_X}
    bos_F(bos_X:bos_q1(bos_c), bos_Y:bos_c):bos_c = bos_X.bos_M(bos_Y)
    bos_G(bos_X:bos_c):bos_q0(bos_c) = bos_X

# A body over a class that inherits an instance of a parametric type over itself
bos_s30 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):int =
        var bos_N:int = 0
        var bos_Y:?bos_c = option{bos_X}
        for (bos_I := 0..3, bos_Z := bos_Y?):
            set bos_Y = bos_Z.bos_V
            set bos_N += 1
        bos_N

# A body over a class that inherits an instance of a parametric type over itself
bos_s31 := module:
    bos_p0(t:type) := class{bos_V:[]t = array{}}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):int = bos_X.bos_V.Length + (for (bos_Z : bos_X.bos_V) { bos_Z.bos_V.Length }).Length

# A body over a class that inherits an instance of a parametric type over itself
bos_s32 := module:
    bos_p0(t:type) := class{bos_V:[]t = array{}}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c):[]bos_c = for (bos_Z : bos_X.bos_V, bos_W : bos_Z.bos_V) { bos_W }

# A body over a class that inherits an instance of a parametric type over itself
bos_s33 := module:
    bos_p0(t:type) := class{bos_V:[int]t = map{}}
    bos_c := class(bos_p0(bos_c)){}
    bos_F(bos_X:bos_c, bos_K:int)<decides><transacts>:bos_c = bos_X.bos_V[bos_K].bos_V[bos_K]

# A body over a class that inherits an instance of a parametric type over itself
bos_s34 := module:
    bos_p0(t:type) := class{bos_V:?t = false}
    bos_p1(t:type) := class(bos_p0(bos_p1(t))){}
    bos_F(bos_X:bos_p1(int)):?bos_p1(int) = bos_X.bos_V
    bos_G(bos_X:bos_p1(int), bos_Y:bos_p1(logic)):int = 0
