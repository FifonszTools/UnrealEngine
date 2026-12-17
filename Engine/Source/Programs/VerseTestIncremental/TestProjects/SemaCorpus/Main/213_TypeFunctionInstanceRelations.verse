# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Instances of the class of a function with no return type as bounds, in overloads, in function types, and where an instance over another argument is expected

# An instance as the bound of a type variable
tfg_cell(t:type) := class:
    Value:t
tfg_int_cell := class(tfg_cell(int)):
    Extra:int = 0
TfgSame(X:t where t:subtype(tfg_cell(int)))<transacts>:t = X
TfgSameCell()<transacts>:tfg_int_cell = TfgSame(tfg_int_cell{Value := 1})

# A type variable with a bound that is a class, and a member read through it
tfg_base := class:
    Id:int = 0
tfg_derived := class(tfg_base):
    Name:string = ""
tfg_holder(t:subtype(tfg_base)) := class:
    Item:t
    Id()<transacts>:int = Item.Id
TfgHolder()<transacts>:tfg_holder(tfg_derived) = tfg_holder(tfg_derived){Item := tfg_derived{}}
TfgName()<transacts>:string = TfgHolder().Item.Name

# Functions of one name over instances of one class
tfg_tag(t:type) := class:
    Value:t
TfgShow(X:tfg_tag(int))<transacts>:int = X.Value
TfgShow(X:tfg_tag(float))<transacts>:float = X.Value
TfgShown()<transacts>:float = TfgShow(tfg_tag(float){Value := 1.0})

# A function type over an instance
tfg_slot(t:type) := class:
    Value:t
tfg_reader(t:type) := type{_(:tfg_slot(t))<transacts>:?t}
TfgRead(S:tfg_slot(int))<transacts>:?int = option{S.Value}
TfgReader:tfg_reader(int) = TfgRead
TfgReadSlot()<decides><transacts>:int = TfgReader(tfg_slot(int){Value := 1})?

# A concrete class and a subtype of an instance
tfg_concrete(t:type) := class<concrete>:
    Value:?t = false
TfgMake(T:concrete_subtype(tfg_concrete(int)))<transacts>:tfg_concrete(int) = T{}
TfgMade()<transacts>:tfg_concrete(int) = TfgMake(tfg_concrete(int))

# An instance where an instance over a wider argument is expected
tfg_ro(t:type) := class:
    Value:t
TfgWiden(X:tfg_ro(int)):tfg_ro(rational) = X
TfgWidenToAny(X:tfg_ro(int)):tfg_ro(any) = X
tfg_low := class{}
tfg_high := class(tfg_low){}
TfgWidenClass(X:tfg_ro(tfg_high)):tfg_ro(tfg_low) = X
tfg_sink(t:type) := class:
    Put(X:t)<transacts>:void = {}
TfgNarrow(X:tfg_sink(rational)):tfg_sink(int) = X
TfgNarrowClass(X:tfg_sink(tfg_low)):tfg_sink(tfg_high) = X

# An alias of an instance where the instance is expected, and the reverse
tfg_item(t:type) := class:
    Value:t
tfg_int_item := tfg_item(int)
TfgToInstance(X:tfg_int_item):tfg_item(int) = X
TfgToAlias(X:tfg_item(int)):tfg_int_item = X

# A function with type variables over an instance and a function
tfg_bag(t:type) := class:
    Value:t
TfgApply(B:tfg_bag(t), F(:t)<transacts>:u where t:type, u:type)<transacts>:tfg_bag(u) = tfg_bag(u){Value := F(B.Value)}
TfgToFloat(X:int)<transacts>:float = X * 1.0
TfgApplied()<transacts>:tfg_bag(float) = TfgApply(tfg_bag(int){Value := 1}, TfgToFloat)

# A tuple of forms of one type variable
tfg_forms(t:type) := tuple(t, []t, ?t)
TfgForms:tfg_forms(int) = (1, array{2}, false)
TfgSecondForm()<decides><transacts>:int = TfgForms(1)[0]

# A struct as the body
tfg_point(t:type) := struct<computes>:
    X:t
    Y:t
TfgPoint:tfg_point(int) = tfg_point(int){X := 1, Y := 2}
TfgSum():int = TfgPoint.X + TfgPoint.Y

# A map whose key is an instance of a struct
tfg_key(t:subtype(comparable)) := struct<computes>:
    K:t
TfgKeys:[tfg_key(int)]int = map{}
TfgValues:[int]tfg_key(int) = map{}

# An array of instances and a for over it
tfg_elem(t:type) := class:
    Value:t
TfgElems()<transacts>:[]tfg_elem(int) = array{tfg_elem(int){Value := 1}, tfg_elem(int){Value := 2}}
TfgTotal()<transacts>:int =
    var Total:int = 0
    for (E : TfgElems()):
        set Total += E.Value
    Total

# A function with no return type whose argument is a function type and a tuple
tfg_wrap(t:type) := class:
    Value:t
TfgInc(X:int)<transacts>:int = X + 1
TfgWrapFn()<transacts>:tfg_wrap(type{_(:int)<transacts>:int}) = tfg_wrap(type{_(:int)<transacts>:int}){Value := TfgInc}
TfgWrapTuple()<transacts>:tfg_wrap(tuple(int, string)) = tfg_wrap(tuple(int, string)){Value := (1, "a")}
TfgCallWrapped()<transacts>:int = TfgWrapFn().Value(TfgWrapTuple().Value(0))
