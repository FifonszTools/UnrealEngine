# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Parametric classes, interfaces and unions whose members, methods and variants name the type itself with its own type parameters, uses of them from outside, and parametric classes whose members lead back to an instance of them through another class, a type alias or a super type.

rcg_list(t:type) := class:
    Value:t
    Next:?rcg_list(t) = false

rcg_pair(t:type, u:type) := class:
    First:t
    Second:u
    Next:?rcg_pair(t, u) = false

rcg_tree(t:type) := class<unique>:
    Left:?rcg_tree(t) = false
    Right:?rcg_tree(t) = false
    Children:[]rcg_tree(t) = array{}
    Pick(Other:rcg_tree(t)):?rcg_tree(t) = Other.Left
    Same(Other:rcg_tree(t)):rcg_tree(t) = Other

rcg_int_tree := class(rcg_tree(int)){}

rcg_keyed(t:subtype(comparable)) := class<concrete>:
    Keys:[t]rcg_keyed(t) = map{}
    var Next:?rcg_keyed(t) = false

rcg_source(t:type) := interface:
    Next():?rcg_source(t)

rcg_source_impl(t:type) := class(rcg_source(t)):
    Next<override>():?rcg_source(t) = false

rcg_base(t:type) := class{}

rcg_derived(t:type) := class(rcg_base(t)):
    Next:?rcg_derived(t) = false
    Other:?rcg_base(int) = false

rcg_variant(t:type) := union{ Leaf : t, Node : []rcg_variant(t) }

rcg_first(t:type) := class:
    Next:?rcg_second(int) = false

rcg_second(t:type) := class:
    Count:int = 0

rcg_local(t:type) := class:
    Make():void =
        X:?rcg_local(int) = false

rcg_holder := class:
    A:?rcg_list(rcg_holder) = false
    B:?rcg_list(rcg_list(int)) = false
    C:?rcg_first([]int) = false

RcgValue(X:rcg_list(int)):int = X.Value
RcgNext(X:rcg_list(int)):?rcg_list(int) = X.Next
RcgPick(X:rcg_int_tree):?rcg_tree(int) = X.Pick(X)
RcgData(X:rcg_list(t) where t:type):t = X.Value
RcgUse():int = RcgData(rcg_list(int){Value := 1})

rcg_through := class:
    X:?rcg_reached(int) = false

rcg_reached(t:type) := class:
    Y:?rcg_through = false

rcg_by_alias(t:type) := class:
    Y:rcg_alias = array{}

rcg_alias := []rcg_alias_user

rcg_alias_user := class:
    X:?rcg_by_alias(int) = false

rcg_sub := class(rcg_by_super(int)){}

rcg_by_super(t:type) := class:
    Y:?rcg_sub = false

rcg_nested(t:type) := class:
    Next:?rcg_nested(t) = false
    Elements:[]t = array{}
    Get(Other:rcg_nested(t)):[]t = Other.Elements

rcg_nested_user := class:
    W:?rcg_nested(rcg_nested(int)) = false
    U(V:rcg_nested(rcg_nested_user)):?rcg_nested(rcg_nested_user) = V.Next

RcgGet(X:rcg_nested(int), Y:rcg_nested(int)):[]int = X.Get(Y)
