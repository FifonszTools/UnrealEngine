# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Classes, interfaces and structs that are the body of a function with no return type: methods that make instances, members over the class itself, super types that are instances

# A class with methods that make instances of it
tfb_stack(t:type) := class:
    Items:[]t = array{}
    Push(X:t)<transacts>:tfb_stack(t) = tfb_stack(t){Items := Items + array{X}}
    Top()<decides><transacts>:t = Items[Items.Length - 1]
    Size()<computes>:int = Items.Length
TfbUse()<decides><transacts>:int =
    S := tfb_stack(int){}.Push(1).Push(2)
    S.Top[] + S.Size()

# A class that names another parametric class in a member and a method
tfb_node(t:type) := class:
    Value:t
    Next:?tfb_node(t) = false
tfb_list(t:type) := class:
    Head:?tfb_node(t) = false
    First()<decides><transacts>:t = Head?.Value
    Cons(X:t)<transacts>:tfb_list(t) = tfb_list(t){Head := option{tfb_node(t){Value := X, Next := Head}}}
tfb_ints := class(tfb_list(int)):
    Sum():int = if (H := Head?) then H.Value else 0
tfb_named(t:type) := class(tfb_list(t)):
    Name:string = ""
TfbNamed()<transacts>:tfb_named(float) = tfb_named(float){}
TfbFirst()<decides><transacts>:float = TfbNamed().Cons(1.0).First[]

# An interface and a class of it
tfb_source(t:type) := interface:
    Next()<decides><transacts>:t
tfb_const(t:type) := class(tfb_source(t)):
    Value:t
    Next<override>()<decides><transacts>:t = Value
TfbNext(S:tfb_source(t) where t:type)<decides><transacts>:t = S.Next[]
TfbNextInt()<decides><transacts>:int = TfbNext[tfb_const(int){Value := 1}]

# A struct of two type variables
tfb_pair(t:type, u:type) := struct:
    First:t
    Second:u
TfbSwap(P:tfb_pair(t, u) where t:type, u:type):tfb_pair(u, t) = tfb_pair(u, t){First := P.Second, Second := P.First}
TfbSwapped():tfb_pair(string, int) = TfbSwap(tfb_pair(int, string){First := 1, Second := "a"})

# A class over an interface of a tuple of its type variable
tfg_source(t:type) := interface:
    Next()<transacts>:t
tfg_pairs(t:type) := class(tfg_source(tuple(t, t))):
    Value:t
    Next<override>()<transacts>:tuple(t, t) = (Value, Value)
TfgNext(S:tfg_source(tuple(int, int)))<transacts>:int = S.Next()(0)
TfgNextOfPairs()<transacts>:int = TfgNext(tfg_pairs(int){Value := 1})

# A member that is a function giving an instance of the class
tfg_gen(t:type) := class:
    Value:t
    Next:type{_()<transacts>:?tfg_gen(t)}
TfgNone()<transacts>:?tfg_gen(int) = false
TfgGen()<transacts>:tfg_gen(int) = tfg_gen(int){Value := 1, Next := TfgNone}
TfgSecond()<decides><transacts>:int = TfgGen().Next()?.Value

# A subclass of an instance where the instance is expected
tfg_list(t:type) := class:
    Items:[]t = array{}
tfg_named(t:type) := class(tfg_list(t)):
    Name:string = ""
TfgUp(X:tfg_named(int))<transacts>:tfg_list(int) = X
TfgUpItems()<transacts>:[]int = TfgUp(tfg_named(int){}).Items

# A type variable of the function as the argument of an instance in a method's parameter
tfg_acc(t:type) := class:
    Value:t
    Merge(Other:tfg_acc(t), F:type{_(:t, :t)<transacts>:t})<transacts>:tfg_acc(t) = tfg_acc(t){Value := F(Value, Other.Value)}
TfgAdd(X:int, Y:int)<transacts>:int = X + Y
TfgMerged()<transacts>:int = tfg_acc(int){Value := 1}.Merge(tfg_acc(int){Value := 2}, TfgAdd).Value

# A class with a member over the class's own instance in an array and an option
tfg_tree(t:type) := class:
    Value:t
    Children:[]tfg_tree(t) = array{}
    Parent:?tfg_tree(t) = false
TfgTree()<transacts>:tfg_tree(int) = tfg_tree(int){Value := 1}
TfgUpValue()<decides><transacts>:int = TfgTree().Children[0].Parent?.Value

# An instance over an instance of the same class
tfg_nest(t:type) := class:
    Value:t
TfgNest()<transacts>:tfg_nest(tfg_nest(int)) = tfg_nest(tfg_nest(int)){Value := tfg_nest(int){Value := 1}}
TfgNested()<transacts>:int = TfgNest().Value.Value
TfgFlatten(X:tfg_nest(tfg_nest(t)) where t:type)<transacts>:tfg_nest(t) = X.Value
TfgFlat()<transacts>:int = TfgFlatten(TfgNest()).Value

# A method that overrides one of a parametric super class with the argument in place
tfg_shape(t:type) := class<abstract>:
    Area()<transacts>:t
    Scale(By:t)<transacts>:t
tfg_square := class(tfg_shape(float)):
    Side:float = 1.0
    Area<override>()<transacts>:float = Side * Side
    Scale<override>(By:float)<transacts>:float = Side * By
TfgArea(S:tfg_shape(float))<transacts>:float = S.Area() + S.Scale(2.0)
TfgSquareArea()<transacts>:float = TfgArea(tfg_square{})
