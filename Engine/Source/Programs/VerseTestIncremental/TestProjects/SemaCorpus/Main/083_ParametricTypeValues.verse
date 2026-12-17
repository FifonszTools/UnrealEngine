# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A parametric type that is called where a value is expected: `p(int){..}`, the archetype of an instance, whose members have the instance's arguments in their types, and `p(int)` alone, a type. The parametric types are those of 004_Functions.verse, 024_TypeRelations.verse and 035_Instances.verse: a class with one and with two parameters, a struct, a class with a `var` member, a parametric class that inherits from an instance, and here a class that inherits from an instance. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ptv_class := class {}

# The archetype of an instance
PtvMakeInt():fn_box(int) = fn_box(int){Value := 1}
PtvMakeFloat():fn_box(float) = fn_box(float){Value := 1.0}
PtvMakeClass():fn_box(ptv_class) = fn_box(ptv_class){Value := ptv_class{}}
PtvMakeEmpty():fn_concrete_box(int) = fn_concrete_box(int){}
PtvMakeDefault():fn_concrete_box(int) = fn_concrete_box(int){V := 2}
PtvMakeTwo():fn_pair(int, float) = fn_pair(int, float){A := 1, B := 2.0}
PtvMakeNested():fn_box(fn_box(int)) = fn_box(fn_box(int)){Value := fn_box(int){Value := 1}}
PtvMakeAny():fn_box(any) = fn_box(any){Value := 1}
PtvInLocal():int =
    X := fn_box(int){Value := 1}
    X.Value
PtvWithLocalType():int =
    X:fn_box(int) = fn_box(int){Value := 1}
    X.Value

# The call alone is a type
PtvTypeOf():type = fn_box(int)
PtvTakesType(T:type):void = {}
PtvPassesType():void = PtvTakesType(fn_box(int))

# A `var` member, and the members of the instance a parametric class inherits from
PtvMakeVar()<transacts>:rv_p(int) = rv_p(int){V := option{1}, W := option{2}}
PtvMakeMid():zi_mid(int) = zi_mid(int){B := option{1}, M := array{2, 3}}

# A class that inherits from an instance
ptv_sub := class(fn_box(int)):
    Other:float = 0.0

PtvMakeSub():ptv_sub = ptv_sub{Value := 1, Other := 2.0}
PtvSubAsBox():fn_box(int) = ptv_sub{Value := 1}

# A struct, and an instance of the type variable of a function
PtvMakeStruct():fn_pstruct(int) = fn_pstruct(int){V := 1}
PtvGeneric(X:t where t:type):fn_pstruct(t) = fn_pstruct(t){V := X}
PtvUseGeneric():int = PtvGeneric(1).V
