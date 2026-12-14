# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The relations between types: `semacompare Main` relates the type of each data definition of a snippet to that of the next one, and the type of each function to that of the next one. The order of the definitions is what is compared, so a definition is only ever added at the end of the file. Every fact `semacompare Main` lists of this file is expected to be `same`.

zr_base := class{}
zr_derived := class(zr_base){}
zr_leaf := class(zr_derived){}
zr_other := class{}
zr_iface := interface{}
zr_sub_iface := interface(zr_iface){}
zr_left := interface(zr_iface){}
zr_right := interface(zr_iface){}
zr_other_iface := interface{}
zr_impl := class(zr_iface){}
zr_sub_impl := class(zr_impl){}
zr_deep_impl := class(zr_sub_iface){}
zr_diamond := class(zr_left, zr_right){}
zr_both := class(zr_base, zr_other_iface){}
zr_struct := struct{V:int = 0}
zr_other_struct := struct{V:int = 0}
zr_enum := enum{One, Two}
zr_other_enum := enum{One, Two}
zr_int_alias := int
zr_base_alias := zr_base
zr_alias_of_alias := zr_int_alias
zr_param(t:type) := class{}
zr_param_iface(t:type) := interface{}

# The types that their kind alone says, each against the next
ZrFalse:?false = false
ZrTrue:?true = false
ZrLogic:?logic = false
ZrVoid:?void = false
ZrAny:?any = false
ZrComparable:?comparable = false
ZrRational:?rational = false
ZrInt:?int = false
ZrFloat:?float = false
ZrChar:?char = false
ZrChar32:?char32 = false
ZrString:?string = false
ZrCharArray:?[]char = false
ZrComparableAgain:?comparable = false
ZrFloatAgain:?float = false
ZrCharAgain:?char = false
ZrAnyAgain:?any = false
ZrVoidAgain:?void = false
ZrTrueAgain:?true = false
ZrIntAgain:?int = false

# With no option around them: void on the right is `true` to a subtype test and `any` to a match
ZrPlainInt:int = 0
ZrPlainVoid:void = 0
ZrPlainAny:any = 0
ZrPlainComparable:comparable = 0
ZrPlainRational:rational = 0
ZrPlainLogic:logic = false
ZrPlainTuple:tuple() = ()
ZrPlainVoidAgain:void = 0
ZrPlainLogicAgain:logic = false
ZrPlainArray:[]int = array{}
ZrPlainTupleAgain:tuple() = ()

# Ranges of ints and of floats
ZrIntSmall:?type{X:int where 1 <= X, X <= 5} = false
ZrIntWide:?type{X:int where 0 <= X, X <= 10} = false
ZrIntOpenHigh:?type{X:int where 0 <= X} = false
ZrIntOpenLow:?type{X:int where X <= 10} = false
ZrIntAll:?int = false
ZrIntEmpty:?type{X:int where X > 5, X < 5} = false
ZrIntOneRange:?type{X:int where 1 <= X, X <= 1} = false
ZrIntRational:?rational = false
ZrFloatSmall:?type{X:float where 1.0 <= X, X <= 5.0} = false
ZrFloatWide:?type{X:float where 0.0 <= X, X <= 10.0} = false
ZrFloatOpenHigh:?type{X:float where 0.0 <= X} = false
ZrFloatAll:?float = false
ZrFloatOpenLow:?type{X:float where X <= 10.0} = false
ZrFloatComparable:?comparable = false
ZrIntComparable:?type{X:int where 0 <= X, X <= 10} = false
ZrFloatRange:?type{X:float where 0.0 <= X, X <= 10.0} = false

# Arrays, generators, maps and options
ZrArrayInt:[]int = array{}
ZrArrayRational:[]rational = array{}
ZrArrayArrayInt:[][]int = array{}
ZrArrayArrayRational:[][]rational = array{}
ZrArrayComparable:?comparable = false
ZrArrayFloat:[]float = array{}
ZrArrayAny:[]any = array{}
ZrArrayFunction:[]type{_():int} = array{}
ZrArrayFunctionComparable:?comparable = false
ZrGeneratorInt:?generator(int) = false
ZrGeneratorRational:?generator(rational) = false
ZrGeneratorComparable:?comparable = false
ZrGeneratorArray:?[]rational = false
ZrMapIntInt:[int]int = map{}
ZrMapRationalRational:[rational]rational = map{}
ZrMapIntRational:[int]rational = map{}
ZrMapComparable:comparable = 0
ZrMapStringFloat:[string]float = map{}
ZrMapOfFunction:[int]type{_():int} = map{}
ZrMapOfFunctionComparable:?comparable = false
ZrMapOfArray:[int][]int = map{}
ZrArrayOfMap:[][int]int = array{}
ZrOptionInt:?int = false
ZrOptionRational:?rational = false
ZrOptionOption:??int = false
ZrOptionComparable:comparable = 0
ZrOptionLogic:logic = false
ZrOptionFunction:?type{_():int} = false
ZrOptionFunctionComparable:comparable = 0

# Tuples: against a tuple, against an array, a single element, none
ZrTupleIntInt:tuple(int, int) = (1, 2)
ZrTupleRationalRational:tuple(rational, rational) = (1, 2)
ZrTupleArrayRational:[]rational = array{}
ZrTupleIntFloat:tuple(int, float) = (1, 1.0)
ZrTupleArrayInt:[]int = array{}
ZrTupleThree:tuple(int, int, int) = (1, 2, 3)
ZrTupleTwo:tuple(int, int) = (1, 2)
ZrTupleOne:?tuple(int) = false
ZrTupleOneInt:?int = false
ZrTupleOneAgain:?tuple(int) = false
ZrTupleOneArray:?[]int = false
ZrTupleNone:?tuple() = false
ZrTupleNoneArray:?[]int = false
ZrTupleNoneTrue:?true = false
ZrTupleNoneAgain:?tuple() = false
ZrTupleNoneLogic:?logic = false
ZrTupleNested:tuple(tuple(int, int), int) = ((1, 2), 3)
ZrTupleNestedArray:tuple([]rational, rational) = (array{}, 3)
ZrTupleComparable:comparable = 0
ZrTupleOfFloat:tuple(int, float) = (1, 1.0)
ZrTupleOfFunction:?tuple(int, type{_():int}) = false
ZrTupleOfFunctionComparable:?comparable = false
ZrTupleOfArray:?tuple([]int, int) = false
ZrTupleOfArrayComparable:?comparable = false

# Function types: the parameters the other way round, the effects, `closed`, named parameters, void
ZrFunctionWide:?type{_(:rational):int} = false
ZrFunctionNarrow:?type{_(:int):rational} = false
ZrFunctionSame:?type{_(:int):rational} = false
ZrFunctionComputes:?type{_(:int)<computes>:rational} = false
ZrFunctionTransacts:?type{_(:int)<transacts>:rational} = false
ZrFunctionDecides:?type{_(:int)<decides><transacts>:rational} = false
ZrFunctionReads:?type{_(:int)<reads>:rational} = false
ZrFunctionSuspends:?type{_(:int)<suspends>:rational} = false
ZrFunctionClosed:?type{_(:int)<closed>:rational} = false
ZrFunctionOpen:?type{_(:int):rational} = false
ZrFunctionToVoid:?type{_(:int):void} = false
ZrFunctionToInt:?type{_(:int):int} = false
ZrFunctionOfVoid:?type{_(:void):int} = false
ZrFunctionOfAny:?type{_(:any):int} = false
ZrFunctionNoParams:?type{_():int} = false
ZrFunctionEmptyTuple:?type{_(:tuple()):int} = false
ZrFunctionTwoParams:?type{_(:int, :int):int} = false
ZrFunctionTupleParam:?type{_(:tuple(int, int)):int} = false
ZrFunctionArrayParam:?type{_(:[]int):int} = false
ZrFunctionArrow:?([]int -> int) = false
ZrFunctionNamed:?type{_(:int, ?Y:int):int} = false
ZrFunctionNamedDefault:?type{_(:int, ?Y:int = 1):int} = false
ZrFunctionNoNamed:?type{_(:int):int} = false
ZrFunctionNamedWide:?type{_(:int, ?Y:rational = 1):int} = false
ZrFunctionTwoNamed:?type{_(:int, ?Z:int = 1, ?Y:int = 1):int} = false
ZrFunctionTwoNamedOrder:?type{_(:int, ?Y:int = 1, ?Z:int = 1):int} = false
ZrFunctionOtherNamed:?type{_(:int, ?W:int = 1):int} = false
ZrFunctionOnlyNamed:?type{_(?Y:int = 1):int} = false
ZrFunctionOnlyNamedNoDefault:?type{_(?Y:int):int} = false
ZrFunctionNone:?type{_():int} = false
ZrFunctionComparable:?comparable = false
ZrFunctionOfFunction:?type{_(:int -> rational):int} = false
ZrFunctionOfFunctionWide:?type{_(:rational -> int):int} = false
ZrFunctionAny:?any = false

# Types of types
ZrSubtypeDerived:subtype(zr_derived) = zr_derived
ZrSubtypeBase:subtype(zr_base) = zr_base
ZrCastableBase:castable_subtype(zr_base) = zr_derived
ZrSubtypeBaseAgain:subtype(zr_base) = zr_base
ZrType:type = int
ZrSubtypeAny:subtype(any) = int
ZrCastableAny:?castable_subtype(any) = false
ZrConcreteAny:?concrete_subtype(any) = false
ZrCastableConcreteAny:?castable_concrete_subtype(any) = false
ZrCastableAnyAgain:?castable_subtype(any) = false
ZrTypeAgain:?type = false
ZrSubtypeInt:?subtype(int) = false
ZrSubtypeRational:?subtype(rational) = false
ZrSubtypeComparable:?subtype(comparable) = false
ZrSubtypeOfSubtype:?subtype(subtype(int)) = false
ZrSubtypeOfType:?subtype(type) = false
ZrTypeComparable:?comparable = false
ZrSubtypeIface:?subtype(zr_iface) = false
ZrSubtypeImpl:?subtype(zr_impl) = false
ZrSubtypeStruct:?subtype(zr_struct) = false
ZrSubtypeEnum:?subtype(zr_enum) = false

# Classes: itself, a super class, a class further up, another class
ZrBase:?zr_base = false
ZrBaseAgain:?zr_base = false
ZrDerived:?zr_derived = false
ZrLeaf:?zr_leaf = false
ZrBaseThird:?zr_base = false
ZrOther:?zr_other = false
ZrClassAny:?any = false
ZrLeafAgain:?zr_leaf = false
ZrClassInt:?int = false
ZrDerivedAgain:?zr_derived = false

# Interfaces: of the class, through its super class, through a super interface, by two paths, another interface
ZrIface:?zr_iface = false
ZrImpl:?zr_impl = false
ZrSubImpl:?zr_sub_impl = false
ZrIfaceAgain:?zr_iface = false
ZrDeepImpl:?zr_deep_impl = false
ZrSubIface:?zr_sub_iface = false
ZrIfaceThird:?zr_iface = false
ZrDiamond:?zr_diamond = false
ZrLeft:?zr_left = false
ZrRight:?zr_right = false
ZrOtherIface:?zr_other_iface = false
ZrBoth:?zr_both = false
ZrBothBase:?zr_base = false
ZrBothIface:?zr_iface = false
ZrImplAgain:?zr_impl = false
ZrImplBase:?zr_base = false

# Structs and enumerations
ZrStruct:?zr_struct = false
ZrStructAgain:?zr_struct = false
ZrOtherStruct:?zr_other_struct = false
ZrStructClass:?zr_base = false
ZrEnum:?zr_enum = false
ZrEnumAgain:?zr_enum = false
ZrOtherEnum:?zr_other_enum = false
ZrEnumComparable:?comparable = false
ZrPlainEnum:zr_enum = zr_enum.One
ZrPlainEnumComparable:comparable = 0
ZrEnumInt:?int = false

# Aliases: against what they name, and against one another
ZrIntAlias:zr_int_alias = 0
ZrAliasedInt:int = 0
ZrAliasOfAlias:zr_alias_of_alias = 0
ZrIntAliasAgain:zr_int_alias = 0
ZrBaseAlias:?zr_base_alias = false
ZrAliasedBase:?zr_base = false
ZrAliasDerived:?zr_derived = false
ZrBaseAliasAgain:?zr_base_alias = false

# Instances of parametric types with the same arguments. No two definitions have one type: Legacy makes a type of its own of each use of an instance, which normalizes to the one class.
ZrParamTuple:?tuple(zr_param(int), zr_param(int)) = false
ZrParamArray:?[]zr_param(int) = false
ZrParamAny:?[]any = false
ZrParamMap:[int]zr_param(int) = map{}
ZrParamMapRational:[rational]zr_param(int) = map{}
ZrParamIfaceTuple:?tuple(zr_param_iface(int), zr_param_iface(int)) = false
ZrParamIfaceArray:?[]zr_param_iface(int) = false

# Functions: each against the next
ZrF():int = 0
ZrFAgain():int = 0
ZrFRational():rational = 0
ZrFVoid():void = {}
ZrFOfInt(X:int):int = X
ZrFOfRational(X:rational):int = 0
ZrFOfTwo(X:int, Y:int):int = X
ZrFOfTuple(X:tuple(int, int)):int = 0
ZrFNamed(X:int, ?Y:int = 0):int = X
ZrFNamedOther(X:int, ?Z:int = 0):int = X
ZrFOfIntAgain(X:int):int = X
ZrFTransacts(X:int)<transacts>:int = X
ZrFDecides(X:int)<transacts><decides>:int = X
ZrFComputes(X:int)<computes>:int = X
ZrFOfBase(X:zr_base):zr_derived = zr_derived{}
ZrFOfDerived(X:zr_derived):zr_base = X
ZrFOfIface(X:zr_iface):void = {}
ZrFOfImpl(X:zr_impl):void = {}

# Functions with type variables
ZrGeneric(X:t where t:type):t = X
ZrGenericAgain(X:u where u:type):u = X
ZrGenericOfInt(X:int):int = X
ZrGenericComparable(X:t where t:subtype(comparable)):t = X
ZrGenericBase(X:t where t:subtype(zr_base)):t = X
ZrGenericOfBase(X:zr_base):zr_base = X
ZrGenericArray(X:[]t where t:type):[]t = X
ZrGenericOfArray(X:[]int):[]int = X
ZrGenericTwo(X:t, Y:u where t:type, u:type):t = X
ZrGenericTwoSame(X:t, Y:t where t:type):t = X
ZrExplicit(t:type, X:t):t = X
ZrExplicitAgain(u:type, X:u):u = X
ZrExplicitOfInt(X:int):int = X
ZrExplicitBound(t:subtype(zr_base), X:t):t = X
ZrExplicitOnly(t:type):int = 0
ZrExplicitOnlySubtype(t:subtype(int)):int = 0

# From here on a relation may be `not handled` by the queries: instances of one parametric class with other arguments, the
# super types of an instance, the comparability of a class. `semacompare` counts each on its `relations:` line.

# A class with typed members between two definitions of the module: the definitions before and after it are related, and no
# member of the class is
ZrBeforeClass:int = 0
ZrFunctionBeforeClass():int = 0
zr_between := class{V:float = 0.0, M():float = 0.0}
ZrAfterClass:rational = 0
ZrFunctionAfterClass():rational = 0

# Functions with type variables against functions that say yes to one of the relations: a type variable on the left is below
# what its bound is below, and `false` is below a type variable

vv_base := class{}
vv_derived := class(vv_base){}

VvB1(X:t where t:subtype(vv_derived)):vv_base = X
VvB2(X:vv_derived):vv_base = X
VvB3(X:t where t:subtype(vv_base)):vv_base = X
VvB4(X:false):vv_base = vv_base{}
VvB5(X:t where t:type):any = X
VvB6(X:any):any = X
VvB7(X:t where t:type):t = X
VvB8(X:false):any = 0
VvB9(X:t where t:subtype(comparable)):comparable = X
VvB10(X:false):comparable = 0
VvB11(X:t where t:subtype(int)):rational = X
VvB12(X:false):int = 0
VvB13(X:t where t:subtype(int)):int = X
VvB14(X:t where t:subtype(int)):t = X
VvB15(X:[]t where t:subtype(int)):[]int = X
VvB16(X:false):[]rational = array{}
VvB17(X:?t where t:subtype(vv_derived)):?vv_base = X
VvB18(X:false):?vv_base = false
VvB19(X:tuple(t, t) where t:subtype(int)):tuple(int, int) = X
VvB20(X:false):[]int = array{}
VvB21(X:t where t:subtype(int)):void = {}
VvB22(X:false):void = {}
VvB23(t:subtype(vv_base), X:t):vv_base = X
VvB24(t:subtype(vv_base), X:false):vv_base = vv_base{}
VvB25(t:type, X:t):t = X
VvB26(u:type, X:u):u = X
VvB27(t:type, X:t):type = t
VvB28(t:type, X:false):type = t
VvB29(t:subtype(vv_base)):subtype(vv_base) = t
VvB30(t:castable_subtype(vv_base)):castable_subtype(vv_base) = t
VvB31(t:castable_subtype(vv_base)):subtype(vv_base) = t
VvB32(t:subtype(vv_derived)):subtype(vv_base) = t
VvB33(t:subtype(vv_derived)):subtype(vv_derived) = t
VvB34(F:type{_(:t):int}, X:t where t:subtype(int)):int = F(X)
VvB35(F:type{_(:int):int}, X:false):int = 0
VvB36(X:t, Y:u where t:subtype(u), u:subtype(vv_base)):vv_base = X
VvB37(X:false, Y:false):vv_base = vv_base{}
VvB38(X:t, Y:u where t:subtype(u), u:subtype(vv_base)):u = X
VvB39(X:t where t:subtype(comparable)):t = X
VvB40(X:t where t:subtype(int)):comparable = X
VvB41(X:t where t:subtype(vv_base)):comparable = 0
VvB42(X:t where t:subtype([]int)):[]rational = X
VvB43(X:t where t:subtype(tuple(int, int))):[]int = X
VvB44(X:t where t:subtype(?int)):?rational = X
VvB45(X:false):?int = false


# Instances of parametric types met on a walk and through an alias, as the results of functions: Legacy makes a type of each
# use of an instance, so two data definitions of one would differ in `type identity`. Then comparability through a type
# variable inside an array, option, tuple and map

ex_base := class{}
ex_iface := interface{}
ex_p(t:type) := class{V:?t = false}
ex_pi(t:type) := interface{}
ex_pb(t:type) := class(ex_base){}
ex_p_int := ex_p(int)
ex_pi_int := ex_pi(int)
ex_of_p := class(ex_p(int)){}
ex_of_of_p := class(ex_of_p){}
ex_of_pi := class(ex_pi(int)){}
ex_of_of_pi := class(ex_of_pi){}
ex_of_pb := class(ex_pb(int)){}
ex_iface_of_pi := interface(ex_pi(int)){}
ex_impl_of_iface_of_pi := class(ex_iface_of_pi){}
ex_of_alias := class(ex_p_int, ex_pi_int){}

ExPInt():?ex_p(int) = false
ExPIntAlias():?ex_p_int = false
ExOfP():?ex_of_p = false
ExPIntB():?ex_p(int) = false
ExOfOfP():?ex_of_of_p = false
ExPRational():?ex_p(rational) = false
ExOfPB():?ex_of_p = false
ExIface():?ex_iface = false
ExOfOfPB():?ex_of_of_p = false
ExPiInt():?ex_pi(int) = false
ExOfPi():?ex_of_pi = false
ExPiIntAlias():?ex_pi_int = false
ExOfOfPi():?ex_of_of_pi = false
ExPiIntB():?ex_pi(int) = false
ExImplOfIfaceOfPi():?ex_impl_of_iface_of_pi = false
ExPiRational():?ex_pi(rational) = false
ExOfPiB():?ex_of_pi = false
ExBase():?ex_base = false
ExOfPb():?ex_of_pb = false
ExPbInt():?ex_pb(int) = false
ExOfPbB():?ex_of_pb = false
ExIfaceB():?ex_iface = false
ExOfAlias():?ex_of_alias = false
ExPIntC():?ex_p(int) = false
ExOfAliasB():?ex_of_alias = false
ExPiIntC():?ex_pi(int) = false
ExOfAliasC():?ex_of_alias = false
ExPIntAliasB():?ex_p_int = false
ExPiIntAliasB():?ex_pi_int = false
ExArrP():[]ex_p(int) = array{}
ExArrPAlias():[]ex_p_int = array{}
ExFnP():?type{_(:ex_p(int)):ex_p(int)} = false
ExFnOfP():?type{_(:ex_of_p):ex_of_p} = false
ExFnPB():?type{_(:ex_p(int)):ex_of_of_p} = false

ExC1(X:t where t:subtype(comparable)):[]t = array{X}
ExC2(X:false):comparable = 0
ExC3(X:t where t:type):[]t = array{X}
ExC4(X:false):comparable = 0
ExC5(X:t where t:subtype(comparable)):?t = false
ExC6(X:false):comparable = 0
ExC7(X:t where t:subtype(comparable)):tuple(t, int) = (X, 0)
ExC8(X:false):comparable = 0
ExC9(X:t where t:subtype(comparable)):[int]t = map{}
ExC10(X:false):comparable = 0
ExC11(X:t where t:subtype(int)):[t]t = map{}
ExC12(X:false):comparable = 0
ExC13(X:t where t:type):tuple(int, t) = (0, X)
ExC14(X:false):comparable = 0
ExC15(X:t where t:subtype(ex_base)):[]t = array{X}
ExC16(X:false):comparable = 0
ExC17(t:subtype(comparable), X:t):[]t = array{X}
ExC18(X:false, Y:false):comparable = 0
ExC19(t:type, X:t):?t = false
ExC20(X:false, Y:false):comparable = 0


# Pairs of kinds: each data definition is related to the next one, each function to the next function

rv_base := class{}
rv_derived := class(rv_base){}
rv_iface := interface{}
rv_iface2 := interface(rv_iface){}
rv_iface3 := interface(rv_iface2){}
rv_other_iface := interface{}
rv_mid := class(rv_base, rv_iface3){}
rv_leaf := class(rv_mid){}
rv_twice := class(rv_iface2, rv_iface){}
rv_iface_alias := rv_iface
rv_iface3_alias := rv_iface3
rv_base_alias := rv_base
rv_via_alias := class(rv_base_alias, rv_iface3_alias){}
rv_via_alias_leaf := class(rv_via_alias){}
rv_iface_via_alias := interface(rv_iface_alias){}
rv_impl_via_alias := class(rv_iface_via_alias){}
rv_struct := struct{V:int = 0}
rv_enum := enum{A, B}
rv_enum_alias := rv_enum
rv_struct_alias := rv_struct
rv_opt_alias := ?int
rv_arr_alias := []int
rv_map_alias := [int]int
rv_fn_alias := type{_(:int):int}
rv_tuple_alias := tuple(int, int)
rv_range_alias := type{_X:int where 0 <= _X}
rv_sub_alias := subtype(rv_base)
rv_void_alias := void
rv_any_alias := any
rv_p(t:type) := class{V:?t = false, var W:?t = false, M(X:t):t = X}

# void, any and false, on each side and at each depth
RvOptVoid:?void = false
RvOptAny:?any = false
RvOptFalse:?false = false
RvOptVoidB:?void = false
RvOptInt:?int = false
RvOptVoidC:?void = false
RvOptTupleNone:?tuple() = false
RvOptVoidAlias:?rv_void_alias = false
RvOptAnyAlias:?rv_any_alias = false
RvOptVoidD:?void = false
RvArrVoid:[]void = array{}
RvArrAny:[]any = array{}
RvArrInt:[]int = array{}
RvArrVoidB:[]void = array{}
RvArrFalse:[]false = array{}
RvArrIntB:[]int = array{}
RvMapVoid:[int]void = map{}
RvMapAny:[int]any = map{}
RvMapFalse:[false]false = map{}
RvMapInt:[int]int = map{}
RvOptOptVoid:??void = false
RvOptOptAny:??any = false
RvOptOptInt:??int = false
RvOptOptRational:??rational = false
RvOptInt2:?int = false
RvOptOptOptInt:???int = false
RvOptOptFalse:??false = false
RvTupVoid:?tuple(void, any) = false
RvTupAny:?tuple(any, void) = false
RvTupInt:?tuple(int, int) = false
RvTupVoidVoid:?tuple(void, void) = false
RvTupFalse:?tuple(false, false) = false
RvFnVoid:?type{_(:void):void} = false
RvFnAny:?type{_(:any):any} = false
RvFnInt:?type{_(:int):int} = false
RvFnVoidB:?type{_(:void):void} = false
RvFnFalse:?type{_(:false):false} = false
RvFnAnyB:?type{_(:any):any} = false
RvFnNone:?type{_():void} = false
RvFnVoidC:?type{_(:void):void} = false
RvFnTwoVoid:?type{_(:void, :void):void} = false
RvFnTwoAny:?type{_(:any, :any):void} = false

# comparable on the right and on the left of each kind that needs no class
RvCmp01:?comparable = false
RvCmpOptOpt:??int = false
RvCmp02:?comparable = false
RvCmpMap:?[int]int = false
RvCmp03:?comparable = false
RvCmp04:?comparable = false
RvCmpMapOfFn:?[int]type{_():int} = false
RvCmp05:?comparable = false
RvCmpString:?string = false
RvCmp07:?comparable = false
RvCmpArrArrChar:?[][]char = false
RvCmp08:?comparable = false
RvCmpVoid:?void = false
RvCmp09:?comparable = false
RvCmpArrVoid:?[]void = false
RvCmp10:?comparable = false
RvCmpTupleNone:?tuple() = false
RvCmp11:?comparable = false
RvCmpType:?type = false
RvCmp12:?comparable = false
RvCmpSubtype:?subtype(int) = false
RvCmp13:?comparable = false
RvCmpGenerator:?generator(int) = false
RvCmp14:?comparable = false
RvCmpTuple:?tuple(int, []float, ?char, string) = false
RvCmp15:?comparable = false
RvCmpEnum:?rv_enum = false
RvCmp16:?comparable = false
RvCmpRange:?type{_X:int where 0 <= _X} = false
RvCmp17:?comparable = false
RvCmpFloatRange:?type{_X:float where 0.0 <= _X} = false
RvCmp18:?comparable = false
RvCmpAny:?any = false
RvCmp19:?comparable = false
RvCmpFalse:?false = false
RvCmp20:?comparable = false
RvCmpTrue:?true = false
RvCmp21:?comparable = false
RvCmpTupleAny:?tuple(int, any) = false
RvCmp22:?comparable = false
RvCmpTupleOne:?tuple(int) = false
RvCmp23:?comparable = false
RvCmpTupleOneFn:?tuple(type{_():int}) = false
RvCmp24:?comparable = false
RvCmpOptFn:??type{_():int} = false
RvCmp25:?comparable = false
RvCmpEnumAlias:?rv_enum_alias = false
RvCmp26:?comparable = false
RvCmpMapAlias:?rv_map_alias = false
RvCmp27:?comparable = false
RvCmp28:?comparable = false
RvCmpFnAlias:?rv_fn_alias = false
RvArrCmp:?[]comparable = false
RvArrCmpInt:?[]int = false
RvMapCmp:?[comparable]comparable = false
RvMapCmpIntString:?[int]string = false
RvTupleCmp:?tuple(comparable, comparable) = false
RvTupleCmpIntChar:?tuple(int, char) = false
RvArrCmpB:?[]comparable = false
RvTupleCmpFn:?tuple(int, type{_():int}) = false
RvFnOfCmp:?type{_(:comparable):comparable} = false
RvFnOfInt:?type{_(:int):int} = false
RvFnOfAnyToInt:?type{_(:any):int} = false
RvFnOfCmpB:?type{_(:comparable):comparable} = false

# Arrays against tuples
RvArrRational:[]rational = array{}
RvTup3:?tuple(int, int, rational) = false
RvOptArrRational:?[]rational = false
RvTupMixed:?tuple(int, float, string) = false
RvOptArrAny:?[]any = false
RvTupOne:?tuple(int) = false
RvOptArrInt:?[]int = false
RvTupOfArr:?tuple([]int) = false
RvOptArrArr:?[][]int = false
RvTupNone:?tuple() = false
RvOptArrVoid:?[]void = false
RvTupOfTup:?tuple(tuple(int, int), tuple(int, int)) = false
RvOptArrOfTup:?[]tuple(int, int) = false
RvOptArrOfArr:?[][]int = false
RvTupOfTupAlias:?tuple(rv_tuple_alias, rv_tuple_alias) = false
RvOptArrOfArrAlias:?[]rv_arr_alias = false
RvTupleAlias:?rv_tuple_alias = false
RvOptArrAlias:?rv_arr_alias = false
RvTupOneOpt:?tuple(?int) = false
RvOptOptIntB:??int = false
RvTupOneTup:?tuple(tuple(int, int)) = false
RvTupIntInt:?tuple(int, int) = false
RvTupOneB:?tuple(int) = false
RvTupOneRational:?tuple(rational) = false

# Maps
RvMapII:?[int]int = false
RvMapIIB:?[int]int = false
RvMapAlias:?rv_map_alias = false
RvMapRangeKey:?[type{_X:int where 0 <= _X}]int = false
RvMapIntKey:?[int]int = false
RvMapRationalKey:?[rational]int = false
RvMapTupleKey:?[tuple(int, int)]int = false
RvMapStringString:?[string]string = false
RvMapCharArr:?[[]char][]char = false
RvMapMap:?[int][int]int = false
RvMapMapRational:?[int][int]rational = false
RvMapOpt:?[?int]?int = false
RvMapOptRational:?[?rational]?rational = false

# Types of types
RvType:?type = false
RvSubAny:?subtype(any) = false
RvSubBase:?subtype(rv_base) = false
RvSubDerived:?subtype(rv_derived) = false
RvCastBase:?castable_subtype(rv_base) = false
RvCastDerived:?castable_subtype(rv_derived) = false
RvConcBase:?concrete_subtype(rv_base) = false
RvCastConcBase:?castable_concrete_subtype(rv_base) = false
RvCastBaseB:?castable_subtype(rv_base) = false
RvSubBaseB:?subtype(rv_base) = false
RvConcDerived:?concrete_subtype(rv_derived) = false
RvCastConcDerived:?castable_concrete_subtype(rv_derived) = false
RvConcBaseB:?concrete_subtype(rv_base) = false
RvSubIface:?subtype(rv_iface) = false
RvCastMid:?castable_subtype(rv_mid) = false
RvSubIface3:?subtype(rv_iface3) = false
RvSubLeaf:?subtype(rv_leaf) = false
RvSubOptInt:?subtype(?int) = false
RvSubOptRational:?subtype(?rational) = false
RvSubArr:?subtype([]int) = false
RvSubTuple:?subtype(tuple(int, int)) = false
RvSubTupleNone:?subtype(tuple()) = false
RvSubLogic:?subtype(logic) = false
RvSubFn:?subtype(type{_(:int):int}) = false
RvSubFnWide:?subtype(type{_(:rational):int}) = false
RvSubRange:?subtype(type{_X:int where 0 <= _X}) = false
RvSubInt:?subtype(int) = false
RvSubSubInt:?subtype(subtype(int)) = false
RvSubType:?subtype(type) = false
RvSubAlias:?rv_sub_alias = false
RvSubBaseC:?subtype(rv_base) = false
RvSubEnum:?subtype(rv_enum) = false
RvSubStruct:?subtype(rv_struct) = false
RvSubVoid:?subtype(void) = false
RvSubAnyB:?subtype(any) = false
RvSubFalse:?subtype(false) = false
RvSubVoidB:?subtype(void) = false
RvSubCmp:?subtype(comparable) = false
RvSubEnumB:?subtype(rv_enum) = false
RvCastAny:?castable_subtype(any) = false
RvCastBaseC:?castable_subtype(rv_base) = false
RvCastIface:?castable_subtype(rv_iface) = false
RvCastMidB:?castable_subtype(rv_mid) = false
RvArrSub:[]subtype(rv_base) = array{}
RvArrCast:[]castable_subtype(rv_derived) = array{}
RvFnOfSub:?type{_(:subtype(rv_base)):subtype(rv_base)} = false
RvFnOfCast:?type{_(:castable_subtype(rv_base)):castable_subtype(rv_base)} = false

# Interfaces against classes, through super classes and aliases; structs and enumerations
RvIface:?rv_iface = false
RvMid:?rv_mid = false
RvIface3:?rv_iface3 = false
RvLeaf:?rv_leaf = false
RvIface2:?rv_iface2 = false
RvTwice:?rv_twice = false
RvIfaceB:?rv_iface = false
RvViaAlias:?rv_via_alias = false
RvBase:?rv_base = false
RvViaAliasLeaf:?rv_via_alias_leaf = false
RvIfaceC:?rv_iface = false
RvViaAliasLeafB:?rv_via_alias_leaf = false
RvIface3B:?rv_iface3 = false
RvViaAliasB:?rv_via_alias = false
RvBaseAlias:?rv_base_alias = false
RvViaAliasLeafC:?rv_via_alias_leaf = false
RvIfaceAlias:?rv_iface_alias = false
RvImplViaAlias:?rv_impl_via_alias = false
RvIfaceD:?rv_iface = false
RvIfaceViaAlias:?rv_iface_via_alias = false
RvIfaceAliasB:?rv_iface_alias = false
RvOtherIface:?rv_other_iface = false
RvLeafB:?rv_leaf = false
RvStruct:?rv_struct = false
RvIfaceE:?rv_iface = false
RvEnum:?rv_enum = false
RvStructB:?rv_struct = false
RvStructAlias:?rv_struct_alias = false
RvEnumAlias:?rv_enum_alias = false
RvEnumB:?rv_enum = false
RvBaseB:?rv_base = false
RvStructC:?rv_struct = false
RvMidB:?rv_mid = false
RvBaseC:?rv_base = false
RvIface2B:?rv_iface2 = false
RvIface3C:?rv_iface3 = false
RvArrLeaf:[]rv_leaf = array{}
RvArrIface:[]rv_iface = array{}
RvMapLeaf:[int]rv_leaf = map{}
RvMapBase:[int]rv_base = map{}
RvFnLeaf:?type{_(:rv_base):rv_leaf} = false
RvFnBase:?type{_(:rv_leaf):rv_base} = false
RvFnIface:?type{_(:rv_mid):rv_iface} = false
RvFnIfaceB:?type{_(:rv_iface):rv_mid} = false
RvGenLeaf:?generator(rv_leaf) = false
RvGenIface:?generator(rv_iface) = false
RvGenInt:?generator(int) = false
RvGenArr:?[]int = false

# rational, char types, ranges
RvRational:?rational = false
RvRangeNeg:?type{_X:int where _X <= 0} = false
RvRangePos:?type{_X:int where 0 <= _X} = false
RvRangeZero:?type{_X:int where 0 <= _X, _X <= 0} = false
RvRationalB:?rational = false
RvRangeAlias:?rv_range_alias = false
RvRangePosB:?type{_X:int where 0 <= _X} = false
RvRangeBig:?type{_X:int where _X <= 9223372036854775807} = false
RvInt:?int = false
RvRangeSmall:?type{_X:int where -9223372036854775807 <= _X} = false
RvChar:?char = false
RvChar32:?char32 = false
RvIntB:?int = false
RvCharB:?char = false
RvFloat:?float = false
RvFloatPos:?type{_X:float where 0.0 <= _X} = false
RvFloatNeg:?type{_X:float where _X <= 0.0} = false
RvFloatZero:?type{_X:float where 0.0 <= _X, _X <= 0.0} = false
RvFloatNegZero:?type{_X:float where -0.0 <= _X} = false
RvFloatPosB:?type{_X:float where 0.0 <= _X} = false
RvRationalC:?rational = false
RvFloatB:?float = false
RvArrRange:[]type{_X:int where 0 <= _X} = array{}
RvArrIntC:[]int = array{}
RvMapRange:[int]type{_X:int where 0 <= _X} = map{}
RvMapRational:[int]rational = map{}

# Aliases of structural types against what they name
RvOptAlias:rv_opt_alias = false
RvOptIntC:?int = false
RvArrAlias:rv_arr_alias = array{}
RvArrIntD:[]int = array{}
RvMapAliasB:rv_map_alias = map{}
RvMapIntB:[int]int = map{}
RvFnAlias:?rv_fn_alias = false
RvFnIntB:?type{_(:int):int} = false
RvFnOfAlias:?type{_(:rv_opt_alias):rv_arr_alias} = false
RvFnOfAliased:?type{_(:?int):[]int} = false

# Instances of one parametric class with the same arguments, as the results of functions
RvP3():?rv_p(tuple(int)) = false
RvP4():?rv_p(tuple(int)) = false
RvP7():?rv_p(rv_p(int)) = false
RvP8():?rv_p(rv_p(int)) = false
RvP9():?rv_p(any) = false
RvP10():?rv_p(any) = false
RvP11():?rv_p(rv_opt_alias) = false
RvP12():?rv_p(?int) = false

# Functions: effects
RvE1(X:int)<computes>:int = X
RvE2(X:int)<reads>:int = X
RvE3(X:int)<allocates>:int = X
RvE4(X:int)<reads><allocates>:int = X
RvE5(X:int)<transacts>:int = X
RvE6(X:int)<decides><computes>:int = X
RvE7(X:int)<reads><decides>:int = X
RvE8(X:int)<transacts><decides>:int = X
RvE9(X:int)<suspends>:void = {}
RvE10(X:int)<suspends><transacts>:void = {}
RvE11(X:int):void = {}
RvE12(X:int)<writes>:void = {}
RvE13(X:int)<reads><writes>:void = {}
RvE14(X:int)<transacts>:void = {}

# Functions: void and any, tuples of one element
RvV1(X:void):void = {}
RvV2(X:any):void = {}
RvV3(X:int):void = {}
RvV4():void = {}
RvV5(X:tuple()):void = {}
RvV6(X:tuple(int)):void = {}
RvV7(X:int):void = {}
RvV8(X:tuple(int, int)):void = {}
RvV9(X:int, Y:int):void = {}
RvV10(X:[]int):void = {}
RvV11(X:tuple(int), Y:tuple(int)):void = {}
RvV12(X:int):any = X
RvV13(X:int):int = X
RvV14(X:int):void = {}
RvV15(X:false):int = 0
RvV16(X:any):int = 0

# Functions: named parameters. A name first met later in the file is at a higher address in Legacy's symbol table.
RvN1(?Ab:int = 0, ?aB:int = 0):void = {}
RvN2(?aB:int = 0, ?Ab:int = 0):void = {}
RvN3(?Ab:int = 0):void = {}
RvN4(?aB:int = 0):void = {}
RvN5(?A:int = 0, ?AB:int = 0, ?ABC:int = 0):void = {}
RvN6(?ABC:int = 0, ?A:int = 0, ?AB:int = 0):void = {}
RvN7(?AB:int = 0, ?ABC:rational = 0, ?A:int = 0):void = {}
RvN8(?A:int = 0, ?ABC:int = 0):void = {}
RvN9(?AB:int = 0):void = {}
RvN10(?Zeta:int = 0, ?Alpha:int = 0, ?Mid:int = 0, ?beta:int = 0):void = {}
RvN11(?beta:int = 0, ?Mid:int = 0, ?Alpha:int = 0, ?Zeta:int = 0):void = {}
RvN12(?Zeta:int, ?Alpha:int = 0):void = {}
RvN13(?Alpha:int, ?Zeta:int = 0):void = {}
RvN14(X:int, ?Zeta:int = 0, ?Alpha:int = 0):void = {}
RvN15(X:int):void = {}
RvN16(X:int, Y:int, ?Alpha:int = 0):void = {}
RvN17(X:tuple(int, int), ?Alpha:int = 0):void = {}
RvN18(?Alpha:int = 0):void = {}
RvN19():void = {}
RvN20(?Alpha:int):void = {}
RvN21(Alpha:int):void = {}
RvN22(?Alpha:int, ?Mid:int, ?Zeta:int):void = {}
RvN23(?Zeta:int, ?Mid:int, ?Alpha:int):void = {}
RvN24(?Zeta:int, ?Alpha:int):void = {}
RvN25(?Zeta:int, ?Mid:int = 0, ?Alpha:int):void = {}
RvN26(?mid:int = 0, ?Zeta:int, ?Alpha:int):void = {}
RvN27(?Alpha:rational, ?Zeta:int):void = {}
RvN28(?Alpha:int, ?Zeta:rational):void = {}
RvN29(?alpha:int, ?Zeta:rational):void = {}
RvN30(?Alphabet:int, ?Zeta:rational):void = {}
RvN31(?Alpha:int, ?Alphabet:int = 0, ?Zeta:rational):void = {}

# Functions with type variables
RvG1(X:t, Y:u where t:subtype(u), u:type):u = Y
RvG2(X:t, Y:u where t:type, u:type):u = Y
RvG3(X:t where t:castable_subtype(rv_base)):t = X
RvG4(X:t where t:subtype(rv_base)):t = X
RvG5(X:rv_derived):rv_base = X
RvG6(t:type, X:[]t):[]t = X
RvG7(X:[]t where t:type):[]t = X
RvG8(X:?t where t:subtype(comparable)):?t = X
RvG9(X:?int):?int = X
RvG10(F:type{_(:t):t}, X:t where t:type):t = X
RvG11(F:type{_(:int):int}, X:int):int = X
RvG12(t:subtype(comparable), X:t):t = X
RvG13(t:type, X:t):t = X
RvG14(t:subtype(rv_base), u:subtype(t), X:u):t = X
RvG15(X:rv_base):rv_base = X
