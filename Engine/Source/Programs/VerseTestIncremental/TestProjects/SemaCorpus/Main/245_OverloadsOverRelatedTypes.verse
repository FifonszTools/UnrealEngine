# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Overloads whose parameter types are classes and instances that name each other, and are distinct.

# Two overloads over classes that are not related
rol_o2 := module:
    rol_c := class{}
    rol_d := class{}
    rol_F(rol_X:rol_c):void = {}
    rol_F(rol_X:rol_d):void = {}

# The functions first
rol_o2o := module:
    rol_F(rol_X:rol_d):void = {}
    rol_F(rol_X:rol_c):void = {}
    rol_d := class{}
    rol_c := class{}

# The parametric class with a member of its parameter
rol_o6m := module:
    rol_p(t:type) := class{rol_Y:?t = false}
    rol_F(rol_X:rol_p(int)):void = {}
    rol_F(rol_X:rol_p(float)):void = {}

# The two parameter classes not related
rol_o17u := module:
    rol_a := class{}
    rol_b := class{}
    rol_c := class{rol_F(rol_X:rol_a):void = {}}
    rol_d := class(rol_c){rol_F(rol_X:rol_b):void = {}}

# Two overloads over two classes of functions with no parameter that hold each other
rol_o21 := module:
    rol_node() := class{rol_Next:?rol_leaf() = false}
    rol_leaf() := class{rol_Back:?rol_node() = false}
    rol_F(rol_X:rol_node()):void = {}
    rol_F(rol_X:rol_leaf()):void = {}
