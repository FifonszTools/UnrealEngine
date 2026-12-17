# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A class whose super type is an alias that names the class, the class written before the alias

# A class that inherits an alias of an instance of a parametric class over the class
rsa_a1 := module:
    rsa_p(t:type) := class{}
    rsa_c := class(rsa_al){}
    rsa_al := rsa_p(rsa_c)

# The parametric class last
rsa_a1p := module:
    rsa_c := class(rsa_al){}
    rsa_al := rsa_p(rsa_c)
    rsa_p(t:type) := class{}

# A class that inherits an alias of an instance of a parametric interface over the class
rsa_a3 := module:
    rsa_i(t:type) := interface{}
    rsa_c := class(rsa_al){}
    rsa_al := rsa_i(rsa_c)

# A class that inherits an instance over an alias of an array of the class
rsa_a5 := module:
    rsa_p(t:type) := class{}
    rsa_c := class(rsa_p(rsa_al)){}
    rsa_al := []rsa_c

# A class that inherits an instance over an alias of an option of the class
rsa_a5q := module:
    rsa_p(t:type) := class{}
    rsa_c := class(rsa_p(rsa_al)){}
    rsa_al := ?rsa_c

# A class that inherits an alias of an instance over the class and overrides a member typed by the parameter
rsa_a7 := module:
    rsa_p(t:type) := class{rsa_X:?t = false}
    rsa_d := class(rsa_al){rsa_X<override>:?rsa_d = false}
    rsa_al := rsa_p(rsa_d)

# A signature that names the alias, written after the class
rsa_a6o := module:
    rsa_p(t:type) := class{}
    rsa_c := class(rsa_al){}
    rsa_F(rsa_X:rsa_al):void = {}
    rsa_al := rsa_p(rsa_c)

# A class that inherits an alias of a class with no parameter that holds the class
rsa_a2 := module:
    rsa_c := class(rsa_al){}
    rsa_al := rsa_b
    rsa_b := class{rsa_X:?rsa_c = false}

# The alias first
rsa_a2o := module:
    rsa_al := rsa_b
    rsa_c := class(rsa_al){}
    rsa_b := class{rsa_X:?rsa_c = false}

# A class with a member of an alias of an option of the class
rsa_a4 := module:
    rsa_c := class{rsa_Next:?rsa_al = false}
    rsa_al := ?rsa_c

# The alias first
rsa_a4o := module:
    rsa_al := ?rsa_c
    rsa_c := class{rsa_Next:?rsa_al = false}
