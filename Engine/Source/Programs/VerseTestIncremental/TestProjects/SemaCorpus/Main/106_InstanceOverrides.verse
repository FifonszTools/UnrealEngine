# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Members a class inherits through an instance of a parametric class or interface and overrides: a method and data, through two instances, in the class of a parametric type with its own type variable, of an interface, an override of an override, a type that is a subtype by the instance's argument, over a class that is not parametric, in a concrete class, implemented in a class between; uses of such members; and overloads of a method inherited through an instance. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A method and data
io_base(t:type) := class<abstract>{IoF():t; IoX:?t = false}
io_int := class(io_base(int)){IoF<override>():int = 1; IoX<override>:?int = false}

# Through two instances
io_a(t:type) := class<abstract>{IoG():t}
io_b(u:type) := class<abstract>(io_a([]u)){}
io_c := class(io_b(int)){IoG<override>():[]int = array{}}

# The class of a parametric type, with its own type variable for the argument
io_opt(t:type) := class<abstract>{IoH():?t}
io_p(t:type) := class(io_opt(t)){IoH<override>():?t = false}

# An interface
io_i(t:type) := interface{IoM():t}
io_impl := class(io_i(int)){IoM<override>():int = 1}

# An override of an override
io_ca(t:type) := class<abstract>{IoN():t}
io_cb(u:type) := class<abstract>(io_ca(u)){IoN<override>():u}
io_cc := class(io_cb(int)){IoN<override>():int = 1}

# A type that is a subtype by the instance's argument
io_super := class{}
io_sub := class(io_super){}
io_d(t:type) := class{IoY:?t = false}
io_e := class(io_d(io_super)){IoY<override>:?io_sub = false}

# Over a class that is not parametric
io_plain := class<abstract>{IoP():int}
io_mid(t:type) := class(io_plain){IoP<override>():int = 1}
io_leaf := class(io_mid(int)){IoP<override>():int = 2}

# In a concrete class
io_ci(t:type) := interface{IoV:t}
io_concrete := class<concrete>(io_ci(int)){IoV<override>:int = 1}
io_cm := class(io_ci(int)){IoV<override>:int = 1}
io_concrete_below := class<concrete>(io_cm){}
io_concrete_p(t:type) := class<concrete>(io_ci(?t)){IoV<override>:?t = false}

# A function with no body, implemented in a class between
io_ab(t:type) := class<abstract>{IoQ():t}
io_am := class(io_ab(int)){IoQ<override>():int = 1}
io_al := class(io_am){}

# Uses
IoUse(V:io_int):int = V.IoF()
IoUseBase(V:io_base(int)):int = V.IoF()
IoUseData(V:io_int):?int = V.IoX
io_inh := class(io_d(int)){IoZ:int = 0}
IoUseInherited(V:io_inh):?int = V.IoY

# A method that is an overload of one the class inherits through an instance, whose parameter the instance's argument is
io_ov(t:type) := class{IoOv(X:t):t = X}
io_ov_int := class(io_ov(int)){IoOv(X:float):float = X}
io_ov_sub := class(io_ov_int){IoOv(X:string):string = X}
io_ov_i(t:type) := interface{IoOvI(X:t):t}
io_ov_impl := class(io_ov_i(int)):
    IoOvI<override>(X:int):int = X
    IoOvI(X:float):float = X
io_ov_k(t:type) := class{IoOvK(X:t):void = {}}
io_ov_arr := class(io_ov_k(int)){IoOvK(X:[]int):void = {}}
io_ov_t(u:type) := class(io_ov(int)){IoOv(X:[]u):[]u = X}
