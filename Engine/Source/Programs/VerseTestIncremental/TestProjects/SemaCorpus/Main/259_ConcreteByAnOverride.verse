# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A class that is concrete by an override of data it inherits, asked in a body and in a default value

# As the default of a concrete_subtype member
rco_f4 := module:
    rco_i := interface{rco_V:int}
    rco_c := class(rco_i){rco_V<override>:int = 1}
    rco_d := class{rco_T:concrete_subtype(any) = rco_c}

# In the body of a function
rco_f7 := module:
    rco_i := interface{rco_V:int}
    rco_c := class(rco_i){rco_V<override>:int = 1}
    rco_F(rco_T:concrete_subtype(any)):void = {}
    rco_U():void = rco_F(rco_c)

# No override: the interface gives the default
rco_f9 := module:
    rco_i := interface{rco_V:int = 1}
    rco_c := class(rco_i){}
    rco_p(t:concrete_subtype(any)) := class{}
    rco_d := class{rco_X:?rco_p(rco_c) = false}

# The same with a plain interface
rco_g2 := module:
    rco_i := interface{rco_V:int}
    rco_b := class<abstract>(rco_i){}
    rco_c := class(rco_b, rco_i){rco_V<override>:int = 1}
    rco_F(rco_T:concrete_subtype(any)):void = {}
    rco_U():void = rco_F(rco_c)

# Marked concrete, a plain interface
rco_g4 := module:
    rco_i := interface{rco_V:int}
    rco_b := class<abstract>(rco_i){}
    rco_c := class<concrete>(rco_b, rco_i){rco_V<override>:int = 1}

# The instance once, in a body
rco_g8 := module:
    rco_i(t:type) := interface{rco_V:t}
    rco_c := class(rco_i(int)){rco_V<override>:int = 1}
    rco_F(rco_T:concrete_subtype(any)):void = {}
    rco_U():void = rco_F(rco_c)

# The same with a plain interface
rco_e4 := module:
    rco_i := interface{rco_V:int}
    rco_b := class<abstract>(rco_i){}
    rco_c := class(rco_b, rco_i){rco_V<override>:int = 1}
    rco_d := class{rco_T:concrete_subtype(rco_b) = rco_c}

# Two classes concrete by overrides whose values are archetypes of each other
rco_k9 := module:
    rco_b := class<abstract>{rco_V:?rco_b}
    rco_c := class(rco_b){rco_V<override>:?rco_b = option{rco_d{}}}
    rco_d := class(rco_b){rco_V<override>:?rco_b = option{rco_c{}}}
    rco_F(rco_T:concrete_subtype(any)):void = {}
    rco_U():void = rco_F(rco_c)

# A member of function type whose default makes the class
rco_r1 := module:
    rco_c := class{rco_F:type{_(?rco_X:?rco_c = false):void} = rco_G}
    rco_G(?rco_X:?rco_c = false):void = {}

# The default reads data written after it that is typed by an alias of the function type
rco_r7b := module:
    rco_al := type{_(?rco_X:int = rco_E):int}
    rco_E:int = 1
    rco_d := class{rco_F:?rco_al = false}
