# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A parametric interface or class whose member names a class that inherits an instance of it, with a use of an instance, of the class or none, in the orders in which the class is written before a use of an instance in a declaration; and a class that inherits an instance of a parametric class whose member or argument names an alias of the class, the class written before the alias.

# A parametric interface whose member names a class that inherits an instance of it: the interface first
rbh_k1 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}

# The class first
rbh_k2 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use of an instance over the class, in data: interface class use
rbh_k3 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_D:?rbh_q0(rbh_c0) = false

# A use of an instance over the class, in data: class interface use
rbh_k5 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_D:?rbh_q0(rbh_c0) = false

# A use of an instance over the class, in data: class use interface
rbh_k6 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_D:?rbh_q0(rbh_c0) = false
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use of the instance the class inherits, in data: interface class use
rbh_k9 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_D:?rbh_q0(int) = false

# A use of the instance the class inherits, in data: class interface use
rbh_k11 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_D:?rbh_q0(int) = false

# A use of the instance the class inherits, in data: class use interface
rbh_k12 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_D:?rbh_q0(int) = false
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use of the class, in data: interface class use
rbh_k15 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_D:?rbh_c0 = false

# A use of the class, in data: interface use class
rbh_k16 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_D:?rbh_c0 = false
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}

# A use of the class, in data: class interface use
rbh_k17 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_D:?rbh_c0 = false

# A use of the class, in data: class use interface
rbh_k18 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_D:?rbh_c0 = false
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use of the class, in data: use interface class
rbh_k19 := module:
    rbh_D:?rbh_c0 = false
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}

# A use of the class, in data: use class interface
rbh_k20 := module:
    rbh_D:?rbh_c0 = false
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use of an instance over the class, in a signature: interface class use
rbh_k21 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_F(rbh_X:rbh_q0(rbh_c0)):void = {}

# A use of an instance over the class, in a signature: class interface use
rbh_k23 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_F(rbh_X:rbh_q0(rbh_c0)):void = {}

# A use of an instance over the class, in a signature: class use interface
rbh_k24 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_F(rbh_X:rbh_q0(rbh_c0)):void = {}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use only in a body: interface class use
rbh_k27 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_G():void = { rbh_X:?rbh_q0(rbh_c0) = false }

# A use only in a body: interface use class
rbh_k28 := module:
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_G():void = { rbh_X:?rbh_q0(rbh_c0) = false }
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}

# A use only in a body: class interface use
rbh_k29 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_G():void = { rbh_X:?rbh_q0(rbh_c0) = false }

# A use only in a body: class use interface
rbh_k30 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_G():void = { rbh_X:?rbh_q0(rbh_c0) = false }
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# A use only in a body: use interface class
rbh_k31 := module:
    rbh_G():void = { rbh_X:?rbh_q0(rbh_c0) = false }
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}

# A use only in a body: use class interface
rbh_k32 := module:
    rbh_G():void = { rbh_X:?rbh_q0(rbh_c0) = false }
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>(rbh_X:rbh_c0):rbh_c0 = rbh_X}
    rbh_q0(t:type) := interface{rbh_V(rbh_X:rbh_c0):rbh_c0}

# The member is data: interface class use
rbh_k33 := module:
    rbh_q0(t:type) := interface{rbh_V:?rbh_c0}
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>:?rbh_c0 = false}
    rbh_D:?rbh_q0(rbh_c0) = false

# The member is data: class interface use
rbh_k35 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>:?rbh_c0 = false}
    rbh_q0(t:type) := interface{rbh_V:?rbh_c0}
    rbh_D:?rbh_q0(rbh_c0) = false

# The member is data: class use interface
rbh_k36 := module:
    rbh_c0 := class(rbh_q0(int)){rbh_V<override>:?rbh_c0 = false}
    rbh_D:?rbh_q0(rbh_c0) = false
    rbh_q0(t:type) := interface{rbh_V:?rbh_c0}

# A parametric base class: base class use
rbh_k39 := module:
    rbh_p0(t:type) := class<abstract>{rbh_V:?rbh_c0 = false}
    rbh_c0 := class(rbh_p0(int)){}
    rbh_D:?rbh_p0(rbh_c0) = false

# A parametric base class: class base use
rbh_k41 := module:
    rbh_c0 := class(rbh_p0(int)){}
    rbh_p0(t:type) := class<abstract>{rbh_V:?rbh_c0 = false}
    rbh_D:?rbh_p0(rbh_c0) = false

# A parametric base class: class use base
rbh_k42 := module:
    rbh_c0 := class(rbh_p0(int)){}
    rbh_D:?rbh_p0(rbh_c0) = false
    rbh_p0(t:type) := class<abstract>{rbh_V:?rbh_c0 = false}

# Order caq
rbh_m3 := module:
    rbh_p0(t:type) := class{}
    rbh_c2 := class(rbh_p0(rbh_p1(rbh_c2))){}
    rbh_a0 := rbh_c2
    rbh_p1(t:type) := class{rbh_W:?rbh_a0 = false}

# Order cqa
rbh_m4 := module:
    rbh_p0(t:type) := class{}
    rbh_c2 := class(rbh_p0(rbh_p1(rbh_c2))){}
    rbh_p1(t:type) := class{rbh_W:?rbh_a0 = false}
    rbh_a0 := rbh_c2

# Order qca
rbh_m6 := module:
    rbh_p0(t:type) := class{}
    rbh_p1(t:type) := class{rbh_W:?rbh_a0 = false}
    rbh_c2 := class(rbh_p0(rbh_p1(rbh_c2))){}
    rbh_a0 := rbh_c2

# No alias: the member names the class
rbh_m7 := module:
    rbh_p0(t:type) := class{}
    rbh_c2 := class(rbh_p0(rbh_p1(rbh_c2))){}
    rbh_p1(t:type) := class{rbh_W:?rbh_c2 = false}

# No alias, the parametric class first
rbh_m8 := module:
    rbh_p0(t:type) := class{}
    rbh_p1(t:type) := class{rbh_W:?rbh_c2 = false}
    rbh_c2 := class(rbh_p0(rbh_p1(rbh_c2))){}

# The alias in the super type argument, the alias last
rbh_m10 := module:
    rbh_p0(t:type) := class{}
    rbh_c2 := class(rbh_p0(rbh_p1(rbh_a0))){}
    rbh_p1(t:type) := class{rbh_W:?rbh_c2 = false}
    rbh_a0 := rbh_c2

# The instance is the super type itself, the alias last
rbh_m12 := module:
    rbh_c2 := class(rbh_p1(rbh_c2)){}
    rbh_p1(t:type) := class{rbh_W:?rbh_a0 = false}
    rbh_a0 := rbh_c2

# A class that is not parametric holds the alias
rbh_m14 := module:
    rbh_a0 := rbh_c2
    rbh_c2 := class(rbh_b){}
    rbh_b := class{rbh_W:?rbh_a0 = false}

# A class that is not parametric holds the alias, the base first
rbh_m15 := module:
    rbh_b := class{rbh_W:?rbh_a0 = false}
    rbh_a0 := rbh_c2
    rbh_c2 := class(rbh_b){}
