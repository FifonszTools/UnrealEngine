# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The types of the data members and the signatures of the methods of a class, a struct and an interface, and of the class of a parametric type. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`. Its name sorts after those of the files before it, as that of `015_WithEachAccessLevel.verse`.

mt_other := class{}
mt_enum := enum{MtOne, MtTwo}
mt_alias := []mt_other
mt_holder(t:type) := class:
    MtHeld:?t = false

# Data members of a class: each form of type
mt_data := class:
    MtInt:int = 0
    MtFloat:float = 0.0
    MtString:string = ""
    MtLogic:logic = false
    MtArray:[]int = array{}
    MtMap:[string]int = map{}
    MtOption:?mt_other = false
    MtTuple:tuple(int, ?float) = (0, false)
    MtArrow:int->int
    MtFunction:type{_(:int)<transacts>:?mt_other}
    MtRange:type{X:int where 0 <= X, X < 256} = 0
    MtSubtype:subtype(mt_other)
    MtEnum:mt_enum = mt_enum.MtOne
    MtAlias:mt_alias = array{}
    MtInstance:?mt_holder(int) = false
    MtNested:[]?[string]mt_holder(mt_other) = array{}
    var MtVar:int = 0
    var MtVarOption:?mt_other = false

# A member whose type names its own class, a class and an alias defined after it, and two classes that name each other
mt_node := class:
    MtNext:?mt_node = false
    MtLater:?mt_later = false
    MtLaterAlias:mt_later_alias = array{}
    MtBack(Other:mt_node):?mt_node = false
mt_later := class:
    MtNode:?mt_node = false
mt_later_alias := []mt_later

# Data members of a struct and of an interface
mt_struct := struct:
    MtX:float = 0.0
    MtY:float = 0.0
    MtOthers:[]mt_other = array{}
mt_interface := interface:
    MtField:int
    MtOptional:?mt_other = false
    var MtCount:int = 0

# Methods: each shape of parameter, effects, a function as a parameter, and type variables of the method's own
mt_methods := class:
    MtNone():void = {}
    MtOne(X:int):int = X
    MtTwo(X:int, Y:?mt_other):mt_other = mt_other{}
    MtUnnamed(:int, :float):int = 0
    MtNamed(X:int, ?Y:int, ?Z:float = 1.0):int = X
    MtTupled(X:int, (Y:int, Z:float)):int = X
    MtDecides(X:int)<transacts><decides>:int = X
    MtComputes(X:int)<computes>:int = X
    MtTakes(F(:int):int, X:int):int = F(X)
    MtGives():type{_(:int):int} = MtOne
    MtArray(Xs:[]mt_other):[]mt_other = Xs
    MtWhere(X:t where t:type):t = X
    MtExplicit(t:type, X:t):?t = false
    MtBound(X:t where t:subtype(mt_other)):[]t = array{X}
    MtSelf(Other:mt_methods):mt_methods = Other
mt_interface_methods := interface:
    MtAbstract(X:int):int
    MtDefault(X:int):int = X
    MtMaybe()<transacts><decides>:mt_other
mt_struct_methods := struct:
    MtValue:int = 0

# The members of a subclass: types that name the super class and its members' types
mt_base := class:
    MtBaseData:int = 0
    MtBaseMethod(X:int):int = X
mt_derived := class(mt_base):
    MtDerivedData:?mt_base = false
    MtDerivedMethod(X:mt_base, Y:super):?mt_derived = false

# The class of a parametric type: a type variable in the type of a data member, in a `var`, in a tuple, in an instance of
# another parametric type and in the signature of a method, a parameter with no name, a method with a type variable of its
# own, and a class and an alias defined after the function
mt_box(t:type) := class:
    MtValue:t
mt_pair(t:type, u:type) := class:
    MtFirst:t
    var MtSecond:?u = false
    MtBoth:tuple(t, u)
    MtBoxed:?mt_box(t) = false
    MtArrow:t->u
    MtEarly:?mt_late = false
    MtEarlyAlias:mt_late_alias = array{}
    MtInt:int = 0
    MtSwap(X:t, Y:u):tuple(u, t) = (Y, X)
    MtGet():t = MtFirst
    MtUnnamed(:t, :u):int = 0
    MtOwn(X:v, Y:t where v:type):v = X
    MtExplicit(w:type, X:w, Y:u):?w = false
mt_late := class{}
mt_late_alias := []mt_late
mt_bounded(t:subtype(mt_other)) := class:
    MtBounded:t
    MtMany:[]t = array{}
mt_source(t:type) := interface:
    MtRead():?t
    MtLast:?t = false
mt_cell(t:type) := struct:
    MtCell:t
    MtCells:[]t = array{}
