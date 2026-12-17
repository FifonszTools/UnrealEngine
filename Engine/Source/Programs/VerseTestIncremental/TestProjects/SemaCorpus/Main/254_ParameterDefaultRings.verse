# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Defaults of named parameters that call each other, and that read what is written after them

# Defaults that call each other
rnd_n1 := module:
    rnd_F(?rnd_X:int = rnd_G())<computes>:int = rnd_X
    rnd_G(?rnd_Y:int = rnd_F())<computes>:int = rnd_Y

# Other order
rnd_n1o := module:
    rnd_G(?rnd_Y:int = rnd_F())<computes>:int = rnd_Y
    rnd_F(?rnd_X:int = rnd_G())<computes>:int = rnd_X

# A default calls a function whose default calls a third written first
rnd_n2 := module:
    rnd_H()<computes>:int = 1
    rnd_F(?rnd_X:int = rnd_G())<computes>:int = rnd_X
    rnd_G(?rnd_Y:int = rnd_H())<computes>:int = rnd_Y

# Other order
rnd_n2o := module:
    rnd_F(?rnd_X:int = rnd_G())<computes>:int = rnd_X
    rnd_G(?rnd_Y:int = rnd_H())<computes>:int = rnd_Y
    rnd_H()<computes>:int = 1

# A default of a method reads a member of the subclass
rnd_n6 := module:
    rnd_c := class<computes>:
        rnd_M(?rnd_X:int = rnd_d{}.rnd_B):int = rnd_X
    rnd_d := class<computes>(rnd_c){rnd_B:int = 1}

# Other order
rnd_n6o := module:
    rnd_d := class<computes>(rnd_c){rnd_B:int = 1}
    rnd_c := class<computes>:
        rnd_M(?rnd_X:int = rnd_d{}.rnd_B):int = rnd_X

# A default calls a constructor written after
rnd_n7 := module:
    rnd_F(?rnd_X:rnd_c = rnd_Make(1)):int = rnd_X.rnd_A
    rnd_Make<constructor>(rnd_X:int)<computes> := rnd_c{rnd_A := rnd_X}
    rnd_c := class<computes>{rnd_A:int}

# Other order
rnd_n7o := module:
    rnd_c := class<computes>{rnd_A:int}
    rnd_Make<constructor>(rnd_X:int)<computes> := rnd_c{rnd_A := rnd_X}
    rnd_F(?rnd_X:rnd_c = rnd_Make(1)):int = rnd_X.rnd_A

# A function type whose default calls a function of that type
rnd_n8 := module:
    rnd_U():rnd_al = rnd_F
    rnd_al := type{_(?rnd_Z:int = rnd_F()):int}
    rnd_F(?rnd_Z:int = 1)<computes>:int = rnd_Z

# Other order
rnd_n8o := module:
    rnd_F(?rnd_Z:int = 1)<computes>:int = rnd_Z
    rnd_al := type{_(?rnd_Z:int = rnd_F()):int}
    rnd_U():rnd_al = rnd_F

# An override whose default calls a method of the base written after
rnd_n9 := module:
    rnd_U():int = rnd_d{}.rnd_M()
    rnd_d := class<computes>(rnd_c):
        rnd_M<override>(?rnd_X:int = rnd_c{}.rnd_N()):int = rnd_X
    rnd_c := class<computes>:
        rnd_M(?rnd_X:int = 1):int = rnd_X
        rnd_N()<computes>:int = 2

# Other order
rnd_n9o := module:
    rnd_c := class<computes>:
        rnd_M(?rnd_X:int = 1):int = rnd_X
        rnd_N()<computes>:int = 2
    rnd_d := class<computes>(rnd_c):
        rnd_M<override>(?rnd_X:int = rnd_c{}.rnd_N()):int = rnd_X
    rnd_U():int = rnd_d{}.rnd_M()

# Defaults of two overloads that call each other
rnd_n13 := module:
    rnd_F(rnd_X:int, ?rnd_Y:int = rnd_F(1.0))<computes>:int = rnd_Y
    rnd_F(rnd_X:float, ?rnd_Y:int = rnd_F(1))<computes>:int = rnd_Y

# Other order
rnd_n13o := module:
    rnd_F(rnd_X:float, ?rnd_Y:int = rnd_F(1))<computes>:int = rnd_Y
    rnd_F(rnd_X:int, ?rnd_Y:int = rnd_F(1.0))<computes>:int = rnd_Y

# A default typed by a type function of a class whose method has the default
rnd_n14 := module:
    rnd_mk(t:type) := ?t
    rnd_c := class<computes>{rnd_M(?rnd_X:rnd_mk(rnd_c) = false):rnd_mk(rnd_c) = rnd_X}
    rnd_U():?rnd_c = rnd_c{}.rnd_M()

# Other order
rnd_n14o := module:
    rnd_U():?rnd_c = rnd_c{}.rnd_M()
    rnd_c := class<computes>{rnd_M(?rnd_X:rnd_mk(rnd_c) = false):rnd_mk(rnd_c) = rnd_X}
    rnd_mk(t:type) := ?t

# A default that is the archetype of a subclass written after
rnd_n15 := module:
    rnd_F(?rnd_X:rnd_c = rnd_d{}):int = rnd_X.rnd_A
    rnd_d := class<computes>(rnd_c){}
    rnd_c := class<computes>{rnd_A:int = 1}

# Other order
rnd_n15o := module:
    rnd_c := class<computes>{rnd_A:int = 1}
    rnd_d := class<computes>(rnd_c){}
    rnd_F(?rnd_X:rnd_c = rnd_d{}):int = rnd_X.rnd_A
