# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The uses of the type variables of a function in its type: each type variable of a `where` is in a position that determines it, and none is in the type of a `var` member of a class the function's type has an instance of. Every definition here is valid, beside each rule of the two checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`. The functions with a `where` are methods with no body: the body of a function with type variables is not analyzed.

# A type variable in a parameter: by itself, in an option, an array, a map and a tuple, in a parameter with no name, and two of them
tvu_params := class<abstract>:
    TvuParam(X:t where t:type):t
    TvuOption(X:?t where t:type):?t
    TvuArray(X:[]t where t:type):[]t
    TvuMap(X:[k]v, Y:tuple(k, v) where k:subtype(comparable), v:type):[k]v
    TvuTwo(X:t, Y:u where t:type, u:type):t
    TvuUnnamed(:t where t:type):void
    TvuNoResult(X:t where t:type):void

# The result of a parameter that is a function is an argument position, and so is the parameter of a result that is one
tvu_functions := class<abstract>:
    TvuResultOfParam(G():t where t:type):void
    TvuResultOfTypeParam(G:type{_():t} where t:type):void
    TvuResultOfArrowParam(G:void->t where t:type):void
    TvuParamOfResult(() where t:type):(t->void)

# A type of types of the variable. A bound: a type, and another type variable, which is used where the variable it bounds is. An explicit type parameter, which is not checked
tvu_bounds := interface:
    TvuCastableSubtype(:castable_subtype(t) where t:type):void
    TvuSubtype(:subtype(t) where t:type):void
    TvuBound(X:t where t:subtype(comparable)):t
    TvuBoundByVariable(X:t where u:type, t:subtype(u)):t
    TvuBoundByLaterVariable(X:t where t:subtype(u), u:type):t
    TvuExplicit(t:type):void
    TvuExplicitUsed(t:type, X:t):t
    TvuExplicitBound(t:type, X:u where u:subtype(t)):void

# An instance of a parametric class: the variable is where a member of the class has its parameter
tvu_result(t:type) := class<abstract>{Method():?t}
tvu_property(t:type) := class{Property:?t}
tvu_takes(t:type) := class<abstract>{Method(:t):void}
tvu_instances := class<abstract>:
    TvuInstanceResult(:tvu_result(t) where t:type):void
    TvuInstanceProperty(:tvu_property(t) where t:type):void
    TvuInstanceInResult(() where t:type):?tvu_takes(t)
    TvuInstanceInArray(X:[]tvu_property(t), Y:?tvu_property(t) where t:type):void

# Through what the class inherits
tvu_iface(t:type) := interface{Method():?t}
tvu_iface_under(t:type) := interface(tvu_iface(t)){}
tvu_base(t:type) := class{Property:?t}
tvu_derived(t:type) := class(tvu_base(t)){Other:int = 0}
tvu_inherited := class<abstract>:
    TvuThroughInterface(X:tvu_iface_under(t) where t:type):void
    TvuThroughSuperClass(X:tvu_derived(t) where t:type):void

# A method of a parametric class with the class's variable beside its own
tvu_box(t:type) := class<abstract>:
    Value:?t
    TvuBoxMethod(X:u, Y:t where u:type):u

# A `var` member beside a type variable: the variable is an explicit type parameter, is in another member, is not an argument of the instance, or the `var` is of a class the instance inherits
tvu_var(t:type) := class{var Data:?t = false}
tvu_var_other(t:type) := class{var Count:int = 0, Other:?t = false}
tvu_var_derived(t:type) := class(tvu_var(t)){Other:int = 0}
tvu_vars := class<abstract>:
    TvuVarExplicit(t:type, X:t):?tvu_var(t)
    TvuVarOther(X:tvu_var_other(t) where t:type):void
    TvuVarNoVariable(X:t, Y:tvu_var(int) where t:type):void
    TvuVarInherited(X:tvu_var_derived(t) where t:type):void
