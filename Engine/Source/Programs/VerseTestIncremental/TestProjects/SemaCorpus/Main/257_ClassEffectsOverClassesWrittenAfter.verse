# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Classes with the computes effect whose member defaults and functions make classes written after them

# A computes class whose member default makes a computes class
rce_g3 := module:
    rce_c := class<computes>{rce_A:rce_d = rce_d{}}
    rce_d := class<computes>{}

# Other order
rce_g3o := module:
    rce_d := class<computes>{}
    rce_c := class<computes>{rce_A:rce_d = rce_d{}}

# A member default makes an instance of a parametric computes class over a class with the default effects
rce_g7 := module:
    rce_c := class<computes>{rce_B:rce_p(rce_d) = rce_p(rce_d){}}
    rce_p(t:type) := class<computes>{rce_A:?t = false}
    rce_d := class{}

# Other order
rce_g7o := module:
    rce_d := class{}
    rce_p(t:type) := class<computes>{rce_A:?t = false}
    rce_c := class<computes>{rce_B:rce_p(rce_d) = rce_p(rce_d){}}

# A member default makes an alias of a computes class
rce_g8 := module:
    rce_c := class<computes>{rce_A:rce_al = rce_al{}}
    rce_al := rce_d
    rce_d := class<computes>{}

# Other order
rce_g8o := module:
    rce_d := class<computes>{}
    rce_al := rce_d
    rce_c := class<computes>{rce_A:rce_al = rce_al{}}

# Module data made of a computes class that inherits a computes class
rce_g9 := module:
    rce_D:rce_c = rce_c{}
    rce_c := class<computes>(rce_d){}
    rce_d := class<computes>{}

# Other order
rce_g9o := module:
    rce_d := class<computes>{}
    rce_c := class<computes>(rce_d){}
    rce_D:rce_c = rce_c{}

# Two computes classes whose member defaults make each other in an option
rce_g12 := module:
    rce_a := class<computes>{rce_B:?rce_b = option{rce_b{}}}
    rce_b := class<computes>{rce_A:?rce_a = false}

# Other order
rce_g12o := module:
    rce_b := class<computes>{rce_A:?rce_a = false}
    rce_a := class<computes>{rce_B:?rce_b = option{rce_b{}}}

# A computes class inherits an alias of an instance over itself
rce_g14 := module:
    rce_c := class<computes>(rce_al){}
    rce_al := rce_p(rce_c)
    rce_p(t:type) := class<computes>{}
    rce_U()<computes>:rce_c = rce_c{}

# Other order
rce_g14o := module:
    rce_U()<computes>:rce_c = rce_c{}
    rce_p(t:type) := class<computes>{}
    rce_al := rce_p(rce_c)
    rce_c := class<computes>(rce_al){}

# A computes function makes a class whose base, written after, is computes
rce_g15 := module:
    rce_U()<computes>:rce_c = rce_c{}
    rce_c := class<computes>(rce_d){}
    rce_d := class<computes>(rce_e){}
    rce_e := class<computes>{}

# Other order
rce_g15o := module:
    rce_e := class<computes>{}
    rce_d := class<computes>(rce_e){}
    rce_c := class<computes>(rce_d){}
    rce_U()<computes>:rce_c = rce_c{}
