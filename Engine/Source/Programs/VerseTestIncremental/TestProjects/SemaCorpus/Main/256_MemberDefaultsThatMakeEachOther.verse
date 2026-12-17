# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Member defaults of classes that make each other, module data made of a class whose default reads the data, and a default that reads a final member written before it

# Written before it
rvr_f3o := module:
    rvr_c := class{rvr_B<final>:int = 1; rvr_A:int = rvr_B}

# Two classes whose member defaults make each other
rvr_f7 := module:
    rvr_a := class<computes>{rvr_B:rvr_b = rvr_b{}}
    rvr_b := class<computes>{rvr_A:rvr_a = rvr_a{}}

# Other order
rvr_f7o := module:
    rvr_b := class<computes>{rvr_A:rvr_a = rvr_a{}}
    rvr_a := class<computes>{rvr_B:rvr_b = rvr_b{}}

# Two classes whose member defaults make each other in an option
rvr_f9 := module:
    rvr_a := class<computes>{rvr_B:?rvr_b = option{rvr_b{}}}
    rvr_b := class<computes>{rvr_A:?rvr_a = option{rvr_a{}}}

# Other order
rvr_f9o := module:
    rvr_b := class<computes>{rvr_A:?rvr_a = option{rvr_a{}}}
    rvr_a := class<computes>{rvr_B:?rvr_b = option{rvr_b{}}}

# Module data made of a class whose member default reads the data
rvr_f10 := module:
    rvr_D:rvr_a = rvr_a{}
    rvr_a := class<computes>{rvr_M:int = rvr_D.rvr_M}

# Other order
rvr_f10o := module:
    rvr_a := class<computes>{rvr_M:int = rvr_D.rvr_M}
    rvr_D:rvr_a = rvr_a{}

# Three classes whose member defaults make each other
rvr_f11 := module:
    rvr_a := class<computes>{rvr_B:rvr_b = rvr_b{}}
    rvr_b := class<computes>{rvr_C:rvr_c = rvr_c{}}
    rvr_c := class<computes>{rvr_A:rvr_a = rvr_a{}}

# Other order
rvr_f11o := module:
    rvr_c := class<computes>{rvr_A:rvr_a = rvr_a{}}
    rvr_b := class<computes>{rvr_C:rvr_c = rvr_c{}}
    rvr_a := class<computes>{rvr_B:rvr_b = rvr_b{}}

# A class whose member default makes an instance of a parametric class that holds the class made by default
rvr_f13 := module:
    rvr_c := class<computes>{rvr_M:rvr_p(rvr_c) = rvr_p(rvr_c){}}
    rvr_p(t:type) := class<computes>{rvr_V:?rvr_c = option{rvr_c{}}}

# Other order
rvr_f13o := module:
    rvr_p(t:type) := class<computes>{rvr_V:?rvr_c = option{rvr_c{}}}
    rvr_c := class<computes>{rvr_M:rvr_p(rvr_c) = rvr_p(rvr_c){}}

# A default reads a final member of a class made by the default, which reads back
rvr_f17 := module:
    rvr_a := class<computes>{rvr_X<final>:int = rvr_b{}.rvr_Y}
    rvr_b := class<computes>{rvr_Y<final>:int = rvr_a{}.rvr_X}

# Other order
rvr_f17o := module:
    rvr_b := class<computes>{rvr_Y<final>:int = rvr_a{}.rvr_X}
    rvr_a := class<computes>{rvr_X<final>:int = rvr_b{}.rvr_Y}
