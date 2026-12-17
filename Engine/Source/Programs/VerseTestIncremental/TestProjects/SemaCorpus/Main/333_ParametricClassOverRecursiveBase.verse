# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A parametric class or a plain class that inherits a parametric class that names itself, and bodies over such classes: the forms that are valid on both sides.

# The same with the parameter alone as the argument
pcr_i2 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?pcr_p0(t) = false}
    pcr_p1(t:type) := class(pcr_p0(t)){}
    pcr_F(pcr_X:pcr_p1(int)):pcr_p1(int) = pcr_X

# A plain class inherits the instance over an instance
pcr_i4 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?pcr_p0(t) = false}
    pcr_c := class(pcr_p0(pcr_p0(int))){}
    pcr_F(pcr_X:pcr_c):pcr_c = pcr_X

# The base does not name itself
pcr_i5 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?t = false}
    pcr_p1(t:type) := class(pcr_p0(pcr_p0(t))){}
    pcr_F(pcr_X:pcr_p1(int)):pcr_p1(int) = pcr_X

# An array of the parameter as the argument
pcr_i7 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?pcr_p0(t) = false}
    pcr_p1(t:type) := class(pcr_p0([]t)){}
    pcr_F(pcr_X:pcr_p1(int)):pcr_p1(int) = pcr_X

# No body reads it: a signature alone
pcr_i9 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?pcr_p0(t) = false}
    pcr_p1(t:type) := class(pcr_p0(pcr_p0(t))){}
    pcr_F(pcr_X:pcr_p1(int)):void = {}

# Returned as any
pcr_i13 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?pcr_p0(t) = false}
    pcr_p1(t:type) := class(pcr_p0(pcr_p0(t))){}
    pcr_F(pcr_X:pcr_p1(int)):any = pcr_X

# Two levels of plain instance, the identity over the base instance
pcr_i20 := module:
    pcr_p0(t:type) := class{pcr_W:?pcr_p0(t) = false}
    pcr_F(pcr_X:pcr_p0(pcr_p0(int))):pcr_p0(pcr_p0(int)) = pcr_X

# A body over a class with a member of its own instance
pcr_k4 := module:
    pcr_p0(t:type) := class<abstract>{pcr_W:?pcr_p0(t) = false}
    pcr_p1(t:type) := class(pcr_p0(pcr_p0(t))){}
    pcr_v3(t:type) := union{pcr_Some : t, pcr_None : void}
    pcr_M3(pcr_X:pcr_p1(int)):void = {}
    pcr_D:?pcr_v3(pcr_p1(int)) = false

# A body over a class with a member of its own instance
pcr_k9 := module:
    pcr_p0(t:type) := class<abstract>{pcr_V:?t = false, pcr_W:?pcr_p0(t) = false}
    pcr_v3(t:type) := union{pcr_Some : t, pcr_None : void}
    pcr_M3(pcr_X:pcr_p0(int)):pcr_v3(pcr_p0(int)) = pcr_v3(pcr_p0(int)).pcr_Some(pcr_X)

# A body over a class with a member of its own instance
pcr_k10 := module:
    pcr_p0(t:type) := class{pcr_V:?t = false, pcr_W:?pcr_p0(t) = false}
    pcr_M3(pcr_X:pcr_p0(int), pcr_Y:pcr_p0(int), pcr_C:logic):pcr_p0(int) = if (pcr_C?) then pcr_X else pcr_Y

# A body over a class with a member of its own instance
pcr_k11 := module:
    pcr_p0(t:type) := class{pcr_V:?t = false, pcr_W:?pcr_p0(t) = false}
    pcr_M3(pcr_X:pcr_p0(int)):[]pcr_p0(int) = array{pcr_X, pcr_X}

# A body over a class with a member of its own instance
pcr_k12 := module:
    pcr_p0(t:type) := class{pcr_V:?t = false, pcr_W:?pcr_p0(t) = false}
    pcr_M3():pcr_p0(int) = pcr_p0(int){}

# A body over a class with a member of its own instance
pcr_k13 := module:
    pcr_p0(t:type) := class{pcr_V:?t = false, pcr_W:?pcr_p0(t) = false}
    pcr_M3(pcr_X:pcr_p0(int)):pcr_p0(int) = pcr_p0(int){pcr_W := option{pcr_X}}

# A body over a class with a member of its own instance
pcr_k14 := module:
    pcr_p0(t:type) := class{pcr_V:?t = false, pcr_W:?pcr_p0(t) = false}
    pcr_M3(pcr_X:[]pcr_p0(int)):[]?pcr_p0(int) = for (pcr_Z : pcr_X) { pcr_Z.pcr_W }
