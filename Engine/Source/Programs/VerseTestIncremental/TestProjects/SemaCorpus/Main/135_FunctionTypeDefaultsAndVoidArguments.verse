# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A default of a parameter of the function of `type{_(..):t}`, in the type of a local.

td_a := module:
    F1(?A:int = 1):int = A
    F2(X:int, ?B:int = 4):int = X + B
    Sum():int =
        F:type{_(?A:int = 0):int} = F1
        G:type{_(:int, ?B:int = 0):int} = F2
        F() + G(1)

    F3(?S:string = "a", ?C:char = 'b', ?R:float = 1.0):int = 0
    Literals():type{_(?S:string = "", ?C:char = 'c', ?R:float = 2.0):int} =
        F:type{_(?S:string = "", ?C:char = 'c', ?R:float = 2.0):int} = F3
        F

# `void` in a type that is the argument of a parametric type is `true`.

tv_class(t:type) := class:
    Foo(:t):void = {}
tv_pair(t:type, u:type) := class:
    Foo(:t, :u):void = {}
tv_a := module:
    Plain():void =
        tv_class(void){}.Foo(false)
        tv_class(void){}.Foo()
    OfVoid():void =
        X:void = 1
        tv_class(void){}.Foo(X)
    OfArray():void =
        X:[]true = array{false}
        tv_class([]void){}.Foo(X)
    OfOption():void =
        X:?true = option{false}
        tv_class(?void){}.Foo(X)
    OfSeveral():void =
        tv_pair(void, int){}.Foo(false, 1)
        tv_pair(tuple(void, int), [int]void){}.Foo((false, 1), map{1 => false})
