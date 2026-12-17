# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# What stands in a type position: each kind of definition that is a type, in the value domain of data, in parameters and return types, as a super type, as an argument of a parametric type, as a key, a value and an element, in `type{..}`, through aliases of aliases, by a qualified and a dotted name, by a name that data of another scope has too, the bounds of a `where` in each form that is a range, and data whose type is a type of types where it is written before what names it. Next to each is the rule that an expression that is no type there is reported and is the unknown type. Every fact, identifier line, `expr` line and digest line `semacompare Main` lists of this file is expected to be `same`.

# The definitions that are types
tp_class := class{Field:int = 0}
tp_sub := class(tp_class){Other:int = 0}
tp_struct := struct{Field:int = 0}
tp_interface := interface{Method():void}
tp_enum := enum{tp_first, tp_second}
tp_alias := tp_class
tp_alias_of_alias := tp_alias
tp_array_alias := []tp_alias_of_alias
tp_range := type{_X:int where 0 <= _X, _X < 256}
tp_fn := type{_(:int):tp_class}
tp_param(t:type) := class{Value:?t = false}
tp_two(t:type, u:type) := class{First:?t = false, Second:?u = false}

# The value domain of data
TpOptClass:?tp_class = false
TpOptStruct:?tp_struct = false
TpOptInterface:?tp_interface = false
TpOptEnum:?tp_enum = false
TpOptAlias:?tp_alias = false
TpOptAliasOfAlias:?tp_alias_of_alias = false
TpArrayAlias:tp_array_alias = array{}
TpRange:tp_range = 5
TpOptFn:?tp_fn = false

# Arguments of parametric types
TpOptParam:?tp_param(tp_class) = false
TpOptParamOfAlias:?tp_param(tp_alias_of_alias) = false
TpOptParamOfParam:?tp_param(tp_param(tp_enum)) = false
TpOptTwo:?tp_two(tp_struct, tp_range) = false

# Keys and values of maps, elements of tuples and arrays, function types and `type{..}`
TpMapEnum:[tp_enum]tp_class = map{}
TpMapRange:[tp_range]tp_alias = map{}
TpMapOfArrays:[int][]tp_struct = map{}
TpArrayOfOpt:[]?tp_interface = array{}
TpOptTuple:?tuple(tp_class, tp_struct, tp_enum) = false
TpOptTupleAlias:?tuple(tp_alias, tp_array_alias, tp_range) = false
TpOptArrow:?(tp_class->tp_struct) = false
TpOptTypeFn:?type{_(:tp_alias, :tp_enum):tp_range} = false
TpOptSubtype:?subtype(tp_class) = false

# Parameters and return types
TpParam(X:tp_class):tp_class = X
TpParamAlias(X:tp_alias_of_alias):tp_alias = X
TpParams(X:tp_struct, Y:tp_enum, Z:tp_range):tp_struct = X
TpParamArray(X:[]tp_class, Y:[tp_enum]tp_interface):[]tp_class = X
TpParamTuple(X:tuple(tp_class, tp_struct)):tuple(tp_class, tp_struct) = X
TpParamInstance(X:tp_param(tp_enum)):tp_param(tp_enum) = X
TpParamFn(F:tp_fn):tp_fn = F
TpParamRange(X:type{_Y:int where _Y >= 0}):int = X
TpReturnOpt(X:?tp_sub):?tp_class = X

# Super types
tp_super_alias := class(tp_alias){}
tp_super_alias_of_alias := class(tp_alias_of_alias){}
tp_super_instance := class(tp_param(tp_class)){}
tp_super_two := class(tp_sub, tp_interface){Method<override>():void = {}}
tp_interface_sub := interface(tp_interface){}

# The members of a class
tp_holder := class:
    A:tp_class
    B:[]tp_alias
    C:?tp_param(tp_struct) = false
    D:[tp_enum]tp_range = map{}
    M(X:tp_class, Y:tp_alias_of_alias):tp_class = X

# A qualified and a dotted name
TpInner<public> := module:
    tp_inner_class<public> := class{}
    tp_inner_alias<public> := tp_inner_class
    TpQualified(X:(TpInner:)tp_inner_class):(TpInner:)tp_inner_alias = X
    TpDeep<public> := module:
        tp_deep_class<public> := class{}
        TpQualifiedDeep(X:(TpInner.TpDeep:)tp_deep_class):?(TpInner:)tp_inner_class = false

TpDotted:?TpInner.tp_inner_class = false
TpDottedAlias:?TpInner.tp_inner_alias = false
TpDottedDeep:?TpInner.TpDeep.tp_deep_class = false

# A type whose name data of another scope has too
TpDataScope := module:
    tp_shared:int = 0

TpTypeScope := module:
    tp_shared := class{}
    TpUsesShared:?tp_shared = false
    TpTakesShared(X:tp_shared):tp_shared = X

# The bounds of a `where`
TpWhereLess:type{_X:int where _X < 10} = 0
TpWhereLessEqual:type{_X:int where _X <= 10} = 0
TpWhereGreater:type{_X:int where _X > 0} = 1
TpWhereGreaterEqual:type{_X:int where _X >= 0} = 0
TpWhereFlipped:type{_X:int where 0 < _X, 10 >= _X} = 5
TpWhereNegative:type{_X:int where _X >= -5, _X <= -1} = -3
TpWhereMin:type{_X:int where _X >= -9223372036854775808} = 0
TpWhereMax:type{_X:int where _X <= 9223372036854775807} = 0
TpWhereOfRange:type{_X:tp_range where _X < 100} = 5
TpWhereFloat:type{_X:float where 0.0 <= _X, _X <= 1.0} = 0.5
TpWhereFloatStrict:type{_X:float where _X > 0.0, 1.0 > _X} = 0.5
TpWhereInf:type{_X:float where 0.0 < _X, _X < Inf} = 1.0
TpWhereInfFlipped:type{_X:float where Inf >= _X, -Inf <= _X} = 1.0
TpWhereNegativeInf:type{_X:float where _X > -Inf, _X <= 0.0} = -1.0

# Data whose type is a type of types, named in a type position: written before the definition that names it, in a parameter, a return type, a value domain, a member of a class, what a type alias names and the type of a local
TpType:type = int
TpTypeClass:type = tp_class
TpSubtype:subtype(tp_class) = tp_class
TpTakesType(A:TpType):void = {}
TpTakesTypeClass(A:TpTypeClass):void = {}
TpTakesSubtype(A:TpSubtype):void = {}
TpTakesTypeFormers(A:?TpType, B:[]TpTypeClass, C:[TpType]TpSubtype, D:tuple(TpType, TpTypeClass)):void = {}
TpReturnsOptType():?TpType = false
TpReturnsOptSubtype():?TpSubtype = false
TpOptType:?TpType = false
TpOptTypeClass:?TpTypeClass = false
TpOptSubtypeData:?TpSubtype = false
TpOptTupleOfTypes:?tuple(TpType, TpSubtype) = false
tp_type_holder := class:
    OptType:?TpType = false
    OptSubtype:?TpSubtype = false
    TakesTypeClass(A:TpTypeClass):?TpSubtype = false

tp_type_alias := TpType
tp_opt_subtype_alias := ?TpSubtype
TpOptTypeAlias:?tp_type_alias = false
TpOptSubtypeAlias:tp_opt_subtype_alias = false
TpTypeOfLocal():void =
    Local:?TpType = false

tp_type_local_holder := class:
    TypeOfLocal():void =
        Local:?TpSubtype = false

# A local typed by the type parameter of its class
tp_box(t:type) := class:
    Get(P:t):t =
        Local:t = P
        Local
