# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of a definition: a name that is reserved, and another definition of the name that is found from where the definition is written. Every definition here is valid, beside each rule of the two checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# Names that are close to reserved ones, on each kind of definition
Abstract:int = 0
arrays:int = 0
Await():void = {}
operatorx:int = 0
dc_logic := class{}
dc_enum := enum{Enum, Class, Module}
dc_alias := int
DcImport := import(/Verse.org/Verse)

# The names the legacy compiler lists as not reserved
persistent:float = 1.0
task():void = {}
unknown := struct{}
dc_holder := class{Unknown:int = 0, Task():void = {}}

# The operators that may be defined
dc_num := class{Value:int = 0}
operator'+'(X:dc_num, Y:dc_num):dc_num = X
operator'-'(X:dc_num, Y:dc_num):dc_num = X
operator'*'(X:dc_num, Y:dc_num):dc_num = X
operator'/'(X:dc_num, Y:dc_num):dc_num = X
prefix'-'(X:dc_num):dc_num = X

# One name in two modules, with no `using`, and with a `using` of a module whose definition of the name is not accessible, or is a function with other parameters
dc_m1 := module{DcShared<public>:int = 0, DcHidden:int = 0, DcFn<public>(X:int):void = {}}
dc_m2 := module{DcShared<public>:int = 1, DcHidden:int = 1, DcFn<public>(X:float):void = {}}
dc_m3 := module{using{dc_m1}, DcHidden:int = 2, DcFn(X:float):void = {}}
dc_m4 := module{using{dc_m1}, using{dc_m2}, DcOther:int = 3}

# One name in a class and in a module in its module, in two classes, and a method and a function of its module with other parameters
dc_inner := module{DcNested<public>:int = 0}
dc_c1 := class{DcMember:int = 0, DcNested:int = 0, DcMethod(X:int):void = {}}
dc_c2 := class{DcMember:int = 1, DcMethod(X:int):void = {}}
DcMethod(X:float):void = {}

# A parameter named like a member of a class, like a definition of another module, and like a parameter of another function
DcTakes(DcMember:int, DcShared:int):void = {}
DcTakes2(DcMember:int):void = {}

# Overloads whose parameters are distinct
DcOver(X:int):int = X
DcOver(X:float):float = X
DcOver(X:dc_num):dc_num = X

# An override and what it overrides, two overrides of one definition, and a member named like one the class cannot access
dc_base := class{V:int = 0, M():void = {}, P<private>:int = 0, Q<private>():void = {}}
dc_sub := class(dc_base){V<override>:int = 1, M<override>():void = {}, P:int = 1, Q():void = {}}
dc_sub2 := class(dc_base){V<override>:int = 2, M<override>():void = {}}
dc_subsub := class(dc_sub){V<override>:int = 3, M<override>():void = {}}
dc_iface := interface{Run():void}
dc_impl := class(dc_iface){Run<override>():void = {}}

# Type variables and the parameters of a parametric type
dc_gen(t:type) := class{Item:t}
DcGen(X:t where t:type):t = X
DcGen2(X:u, Y:u where u:type):u = X
