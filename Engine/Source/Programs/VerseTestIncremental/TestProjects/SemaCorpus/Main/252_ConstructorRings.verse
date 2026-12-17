# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Constructor functions written before the classes they make, that delegate to a base constructor written after them, and over classes that name themselves in their super types

# Constructor written before its class
rcn_k1 := module:
    rcn_Make<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_c := class{rcn_A:int}

# Other order
rcn_k1o := module:
    rcn_c := class{rcn_A:int}
    rcn_Make<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}

# A constructor delegates to the base constructor written after
rcn_k5 := module:
    rcn_MakeD<constructor>(rcn_X:int) := rcn_d:
        rcn_B := rcn_X
        rcn_MakeC<constructor>(rcn_X)
    rcn_MakeC<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_d := class(rcn_c){rcn_B:int}
    rcn_c := class{rcn_A:int}

# Other order
rcn_k5o := module:
    rcn_c := class{rcn_A:int}
    rcn_d := class(rcn_c){rcn_B:int}
    rcn_MakeC<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_MakeD<constructor>(rcn_X:int) := rcn_d:
        rcn_B := rcn_X
        rcn_MakeC<constructor>(rcn_X)

# Constructor overloads over classes written after
rcn_k7 := module:
    rcn_U():rcn_c = rcn_Make(rcn_b{})
    rcn_Make<constructor>(rcn_X:rcn_a) := rcn_c{rcn_A := 1}
    rcn_Make<constructor>(rcn_X:rcn_b) := rcn_c{rcn_A := 2}
    rcn_c := class{rcn_A:int}
    rcn_a := class{}
    rcn_b := class{}

# Other order
rcn_k7o := module:
    rcn_b := class{}
    rcn_a := class{}
    rcn_c := class{rcn_A:int}
    rcn_Make<constructor>(rcn_X:rcn_b) := rcn_c{rcn_A := 2}
    rcn_Make<constructor>(rcn_X:rcn_a) := rcn_c{rcn_A := 1}
    rcn_U():rcn_c = rcn_Make(rcn_b{})

# A constructor and a function of one name
rcn_k12 := module:
    rcn_U():rcn_c = rcn_Make(1)
    rcn_V():int = rcn_Make(1.0)
    rcn_Make<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_Make(rcn_X:float):int = 1
    rcn_c := class{rcn_A:int}

# Other order
rcn_k12o := module:
    rcn_c := class{rcn_A:int}
    rcn_Make(rcn_X:float):int = 1
    rcn_Make<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_V():int = rcn_Make(1.0)
    rcn_U():rcn_c = rcn_Make(1)

# A constructor over an alias of the class
rcn_k13 := module:
    rcn_U():rcn_c = rcn_Make(1)
    rcn_Make<constructor>(rcn_X:int) := rcn_al{rcn_A := rcn_X}
    rcn_al := rcn_c
    rcn_c := class{rcn_A:int}

# Other order
rcn_k13o := module:
    rcn_c := class{rcn_A:int}
    rcn_al := rcn_c
    rcn_Make<constructor>(rcn_X:int) := rcn_al{rcn_A := rcn_X}
    rcn_U():rcn_c = rcn_Make(1)

# Constructor of a class that inherits an alias over itself
rcn_k14 := module:
    rcn_c := class(rcn_al){rcn_A:int = 0}
    rcn_al := rcn_p(rcn_c)
    rcn_p(t:type) := class{}
    rcn_Make<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_U():rcn_p(rcn_c) = rcn_Make(1)

# Other order
rcn_k14o := module:
    rcn_U():rcn_p(rcn_c) = rcn_Make(1)
    rcn_Make<constructor>(rcn_X:int) := rcn_c{rcn_A := rcn_X}
    rcn_p(t:type) := class{}
    rcn_al := rcn_p(rcn_c)
    rcn_c := class(rcn_al){rcn_A:int = 0}

# A constructor of the subclass that sets a member of the base typed by the subclass
rcn_k19 := module:
    rcn_MakeD<constructor>(rcn_X:?rcn_d) := rcn_d{rcn_N := rcn_X}
    rcn_d := class(rcn_c){}
    rcn_c := class{rcn_N:?rcn_d}

# Other order
rcn_k19o := module:
    rcn_c := class{rcn_N:?rcn_d}
    rcn_d := class(rcn_c){}
    rcn_MakeD<constructor>(rcn_X:?rcn_d) := rcn_d{rcn_N := rcn_X}

# A constructor whose parameter is a type function of the class it makes
rcn_k20 := module:
    rcn_Make<constructor>(rcn_X:rcn_mk(rcn_c)) := rcn_c{rcn_N := rcn_X}
    rcn_mk(t:type) := ?t
    rcn_c := class{rcn_N:?rcn_c}

# Other order
rcn_k20o := module:
    rcn_c := class{rcn_N:?rcn_c}
    rcn_mk(t:type) := ?t
    rcn_Make<constructor>(rcn_X:rcn_mk(rcn_c)) := rcn_c{rcn_N := rcn_X}

# A constructor of a parametric class over itself
rcn_k21 := module:
    rcn_U():rcn_c = rcn_Make()
    rcn_Make<constructor>() := rcn_c{}
    rcn_c := class(rcn_p(rcn_c)){}
    rcn_p(t:type) := class{rcn_V:?t = false}

# Other order
rcn_k21o := module:
    rcn_p(t:type) := class{rcn_V:?t = false}
    rcn_c := class(rcn_p(rcn_c)){}
    rcn_Make<constructor>() := rcn_c{}
    rcn_U():rcn_c = rcn_Make()
