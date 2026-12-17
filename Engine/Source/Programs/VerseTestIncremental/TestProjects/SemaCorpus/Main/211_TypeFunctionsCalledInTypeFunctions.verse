# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions with no return type whose body calls another, in classes, modules and aliases, used before and after they are written

# A body that calls another function with no return type
tfa_pair(t:type, u:type) := tuple(t, u)
tfa_twice(t:type) := tfa_pair(t, t)
TfaTwice:tfa_twice(int) = (1, 2)
TfaFirst():int = TfaTwice(0)

# Through three functions
tfa_opt(t:type) := ?t
tfa_arr(t:type) := []t
tfa_opt_arr(t:type) := tfa_opt(tfa_arr(t))
TfaOptArr:tfa_opt_arr(int) = option{array{1}}
TfaRead()<decides><transacts>:int = TfaOptArr?[0]

# A map whose key is a type variable with a bound
tfa_map(k:subtype(comparable), v:type) := [k]v
TfaMap:tfa_map(int, float) = map{1 => 1.0}
tfa_keyed(v:type) := tfa_map(int, v)
TfaKeyed:tfa_keyed(logic) = map{1 => true}

# A function type
tfa_fn(t:type, u:type) := type{_(:t):u}
TfaInc(X:int):int = X + 1
TfaFn:tfa_fn(int, int) = TfaInc
TfaCall():int = TfaFn(1)

# As an argument that is a type
tfa_pair2(t:type, u:type) := tuple(t, u)
tfa_twice2(t:type) := tfa_pair2(t, t)
tfa_fn2(t:type, u:type) := type{_(:t):u}
TfaTakesType(T:type):void = {}
TfaGives():void =
    TfaTakesType(tfa_twice2(int))
    TfaTakesType(tfa_fn2(int, float))

# In the signature of a function with a type variable
tfa_arr3(t:type) := []t
TfaHead(X:tfa_arr3(t) where t:type)<decides><transacts>:t = X[0]
TfaHeadOfInts()<decides><transacts>:int = TfaHead[array{1, 2}]

# In a class of a function with no return type
tfa_arr4(t:type) := []t
tfa_opt4(t:type) := ?t
tfa_pair4(t:type, u:type) := tuple(t, u)
tfa_box(t:type) := class:
    Items:tfa_arr4(t) = array{}
    Maybe:tfa_opt4(t) = false
    Both:tfa_pair4(t, t)
TfaBox():tfa_box(int) = tfa_box(int){Both := (1, 2)}
TfaItems():[]int = TfaBox().Items

# No parameter
tfd_ints() := []int
TfdInts:tfd_ints() = array{1}
tfd_c() := class{ X:int = 1 }
TfdC():tfd_c() = tfd_c(){}
TfdX():int = TfdC().X

# In modules, by a using, a path and a qualifier
tfe_m<public> := module:
    tfe_arr<public>(t:type) := []t
    tfe_inner<public> := module:
        tfe_opt<public>(t:type) := ?tfe_arr(t)
tfe_user := module:
    using{tfe_m}
    using{tfe_m.tfe_inner}
    A:tfe_arr(int) = array{}
    B:tfe_opt(int) = false
TfeB:tfe_m.tfe_inner.tfe_opt(int) = false

# A function with no return type used before it is written, and by a later one
TfeEarly:tfe_late(int) = array{}
tfe_later(t:type) := ?tfe_late(t)
tfe_late(t:type) := []t
TfeLater:tfe_later(int) = false

# An alias of an instance, and an alias of the alias
tfe_cell(t:type) := class:
    Value:t
tfe_int_cell := tfe_cell(int)
tfe_int_cell2 := tfe_int_cell
TfeCell():tfe_int_cell2 = tfe_cell(int){Value := 1}
TfeValue():int = TfeCell().Value

# Type variables used in a function type and a map in a class
tfe_table(k:type, v:type) := class:
    Lookup:type{_(:k)<decides><transacts>:v}
    Default:v
    Get(K:k)<transacts>:v = Lookup[K] or Default
TfeFind(K:int)<decides><transacts>:float =
    K = 1
    1.0
TfeTable()<transacts>:tfe_table(int, float) = tfe_table(int, float){Lookup := TfeFind, Default := 0.0}
TfeGet()<transacts>:float = TfeTable().Get(1)

# A function with no return type whose body is an instance of a class of another
tfe_wrap(t:type) := class:
    Wrapped:t
tfe_wrap_opt(t:type) := tfe_wrap(?t)
tfe_wrap_twice(t:type) := tfe_wrap(tfe_wrap(t))
TfeWrapOpt():tfe_wrap_opt(int) = tfe_wrap(?int){Wrapped := false}
TfeWrapTwice():tfe_wrap_twice(int) = tfe_wrap(tfe_wrap(int)){Wrapped := tfe_wrap(int){Wrapped := 1}}
TfeWrapped():int = TfeWrapTwice().Wrapped.Wrapped
