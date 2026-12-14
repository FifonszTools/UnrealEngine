# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The join and the meet of two types: `semacompare Main` lists, of each data definition of a snippet with the next one and of each function with the next one, the join of their positive types and the meet of their negative types. The order of the definitions is what is compared, so a definition is only ever added at the end of the file. Every fact `semacompare Main` lists of this file is expected to be `same`; a join or meet the queries do not handle is counted with its reason on the `relations:` line.

# The pairs are in the order of the cases of SemanticTypeUtils::Join and Meet.

zj_int := int
zj_enum := enum{One, Two}
zj_other_enum := enum{One, Two}
zj_base := class{}
zj_derived := class(zj_base){}
zj_other := class{}

# One normal type: the first as it is given
ZjInt:int = 0
ZjIntAgain:int = 0
ZjAlias:zj_int = 0
ZjAliased:int = 0
ZjAliasAgain:zj_int = 0

# false, true and void
ZjFalse:?false = false
ZjFalseInt:?int = false
ZjFalseAgain:?false = false
ZjTrue:?true = false
ZjTrueInt:?int = false
ZjTrueAgain:?true = false
ZjTrueLogic:?logic = false
ZjTrueThird:?true = false
ZjTrueVoid:?void = false
ZjTrueFourth:?true = false
ZjTrueArray:?[]int = false
ZjTrueFifth:?true = false
ZjTrueTuple:?tuple() = false
ZjVoid:?void = false
ZjVoidInt:?int = false
ZjVoidAgain:?void = false
ZjVoidTuple:?tuple() = false
ZjVoidThird:?void = false
ZjVoidLogic:?logic = false
ZjVoidFourth:?void = false
ZjVoidAny:?any = false
ZjAny:?any = false
ZjAnyInt:?int = false
ZjAnyAgain:?any = false
ZjAnyFunction:?type{_():int} = false

# comparable in a meet: with a type that is comparable, and with one that is not
ZjComparable:?comparable = false
ZjComparableInt:?int = false
ZjComparableAgain:?comparable = false
ZjComparableFunction:?type{_():int} = false
ZjComparableThird:?comparable = false
ZjComparableArray:?[]int = false
ZjComparableFourth:?comparable = false
ZjComparableEnum:?zj_enum = false

# A tuple with an array
ZjTupleIntInt:tuple(int, int) = (1, 2)
ZjTupleArrayRational:[]rational = array{}
ZjTupleIntFloat:tuple(int, float) = (1, 1.0)
ZjTupleArrayInt:[]int = array{}
ZjTupleNone:tuple() = ()
ZjTupleNoneArray:[]int = array{}
ZjTupleOne:?tuple(int) = false
ZjTupleOneArray:?[]rational = false
ZjTupleFunction:?tuple(int, type{_():int}) = false
ZjTupleFunctionArray:?[]int = false

# A tuple with a tuple, and with one type
ZjTupleTwo:tuple(int, int) = (1, 2)
ZjTupleTwoWide:tuple(rational, float) = (1, 1.0)
ZjTupleThree:tuple(int, int, int) = (1, 2, 3)
ZjTupleTwoAgain:tuple(int, rational) = (1, 2)
ZjTupleTwoOther:tuple(rational, int) = (1, 2)
ZjTupleSingle:int = 0
ZjTupleTwoThird:tuple(int, int) = (1, 2)
ZjTupleOfFunction:?tuple(int, type{_():int}) = false
ZjTupleOfThree:?tuple(int, int, int) = false
ZjTupleOneAgain:?tuple(int) = false
ZjTupleOneInt:?int = false
ZjTupleNoneAgain:?tuple() = false
ZjTupleNoneLogic:?logic = false
ZjTupleNoneThird:?tuple() = false
ZjTupleNoneInt:?int = false
ZjTupleNested:tuple(tuple(int, int), int) = ((1, 2), 3)
ZjTupleNestedArray:tuple([]rational, rational) = (array{}, 3)

# Ints: ranges, rational, a comparable type, a type that is not
ZjIntLow:?type{X:int where 1 <= X, X <= 5} = false
ZjIntHigh:?type{X:int where 3 <= X, X <= 10} = false
ZjIntApart:?type{X:int where 20 <= X, X <= 30} = false
ZjIntOpenHigh:?type{X:int where 0 <= X} = false
ZjIntOpenLow:?type{X:int where X <= 10} = false
ZjIntAll:?int = false
ZjIntRange:?type{X:int where 1 <= X, X <= 5} = false
ZjIntRational:?rational = false
ZjIntRangeAgain:?type{X:int where 1 <= X, X <= 5} = false
ZjIntFloat:?float = false
ZjIntThird:?int = false
ZjIntFunction:?type{_():int} = false
ZjIntFourth:?int = false
ZjIntEnum:?zj_enum = false

# Two kinds
ZjFloat:?float = false
ZjFloatArray:?[]int = false
ZjFloatFunction:?type{_():int} = false
ZjFloatChar:?char = false
ZjFloatLogic:?logic = false
ZjFloatString:?string = false
ZjFloatRational:?rational = false
ZjFloatOption:??int = false

# Enumerations
ZjEnum:?zj_enum = false
ZjOtherEnum:?zj_other_enum = false
ZjEnumAgain:?zj_enum = false
ZjPlainEnum:zj_enum = zj_enum.One
ZjPlainOtherEnum:zj_other_enum = zj_other_enum.One

# Types of types
ZjSubtypeInt:?subtype(int) = false
ZjSubtypeRational:?subtype(rational) = false
ZjSubtypeFloat:?subtype(float) = false
ZjType:?type = false
ZjSubtypeIntAgain:?subtype(int) = false
ZjCastableAny:?castable_subtype(any) = false
ZjSubtypeAny:?subtype(any) = false
ZjConcreteAny:?concrete_subtype(any) = false
ZjCastableConcreteAny:?castable_concrete_subtype(any) = false
ZjCastableAnyAgain:?castable_subtype(any) = false
ZjSubtypeOfSubtype:?subtype(subtype(int)) = false
ZjSubtypeOfSubtypeRational:?subtype(subtype(rational)) = false
ZjSubtypeComparable:?subtype(comparable) = false
ZjSubtypeEnum:?subtype(zj_enum) = false

# Arrays, generators, maps and options
ZjArrayInt:[]int = array{}
ZjArrayRational:[]rational = array{}
ZjArrayFloat:[]float = array{}
ZjArrayArrayInt:[][]int = array{}
ZjArrayArrayRational:[][]rational = array{}
ZjGeneratorInt:?generator(int) = false
ZjGeneratorRational:?generator(rational) = false
ZjGeneratorFloat:?generator(float) = false
ZjMapIntInt:[int]int = map{}
ZjMapRationalRational:[rational]rational = map{}
ZjMapIntFloat:[int]float = map{}
ZjMapStringInt:[string]int = map{}
ZjOptionInt:?int = false
ZjOptionRational:?rational = false
ZjOptionOption:??int = false
ZjOptionOptionRational:??rational = false

# Function types: the parameters the other way, the effects
ZjFunction:?type{_(:int):int} = false
ZjFunctionOther:?type{_(:rational)<transacts>:float} = false
ZjFunctionComputes:?type{_(:int)<computes>:rational} = false
ZjFunctionDecides:?type{_(:int)<decides><transacts>:int} = false
ZjFunctionSuspends:?type{_(:int)<suspends>:int} = false
ZjFunctionReads:?type{_(:rational)<reads>:int} = false
ZjFunctionTwo:?type{_(:int, :int):int} = false
ZjFunctionTwoWide:?type{_(:rational, :float):rational} = false
ZjFunctionThree:?type{_(:int, :int, :int):int} = false
ZjFunctionNone:?type{_():int} = false
ZjFunctionVoid:?type{_(:void):void} = false
ZjFunctionAny:?type{_(:any):any} = false
ZjFunctionOfFunction:?type{_(:int -> rational):int} = false
ZjFunctionOfFunctionWide:?type{_(:rational -> int):int} = false

# Named parameters: one name, two names, a value in one or in both, with an array, with one type
ZjNamed:?type{_(?Y:int = 1):int} = false
ZjNamedOther:?type{_(?Z:int = 1):int} = false
ZjNamedNoValue:?type{_(?Y:int):int} = false
ZjNamedOtherNoValue:?type{_(?Z:int):int} = false
ZjNamedValue:?type{_(?Z:int = 1):int} = false
ZjNamedSame:?type{_(?Z:rational = 1):int} = false
ZjNamedSameNoValue:?type{_(?Z:int):int} = false
ZjNamedTwo:?type{_(?Y:int = 1, ?Z:int = 1):int} = false
ZjNamedTwoOrder:?type{_(?Z:rational = 1, ?Y:rational = 1):int} = false
ZjNamedThree:?type{_(?Y:int = 1, ?W:int = 1, ?Z:int):int} = false
ZjNamedOne:?type{_(?Y:int = 1):int} = false
ZjNamedMixed:?type{_(:int, ?Y:int = 1):int} = false
ZjNamedMixedWide:?type{_(:rational, ?Z:int = 1):int} = false
ZjNamedPlain:?type{_(:int):int} = false
ZjNamedMixedNoValue:?type{_(:rational, ?Y:int):int} = false
ZjNamedPlainAgain:?type{_(:int):int} = false
ZjNamedMixedTwo:?type{_(:int, :int, ?Y:int = 1):int} = false
ZjNamedArray:?type{_(:[]int):int} = false
ZjNamedMixedAgain:?type{_(:int, ?Y:int = 1):int} = false
ZjNamedArrayAgain:?type{_(:[]int):int} = false
ZjNamedMixedArray:?type{_(:[]rational, ?Y:int = 1):int} = false
ZjNamedArrayThird:?type{_(:[]int):int} = false
ZjNamedArrayNoValue:?type{_(:int, ?Y:int):int} = false
ZjNamedOnly:?type{_(?Y:int = 1):int} = false
ZjNamedOnlyArray:?type{_(:[]int):int} = false

# Floats: ranges
ZjFloatLow:?type{X:float where 1.0 <= X, X <= 5.0} = false
ZjFloatHigh:?type{X:float where 3.0 <= X, X <= 10.0} = false
ZjFloatOpenHigh:?type{X:float where 0.0 <= X} = false
ZjFloatOpenLow:?type{X:float where X <= 10.0} = false
ZjFloatAll:?float = false
ZjFloatRange:?type{X:float where 1.0 <= X, X <= 5.0} = false

# Classes in a meet: the one that is a subtype of the other, else false
ZjBase:?zj_base = false
ZjDerived:?zj_derived = false
ZjOther:?zj_other = false

# Functions: each against the next
ZjF():int = 0
ZjFRational():rational = 0
ZjFVoid():void = {}
ZjFLogic():logic = false
ZjFOfInt(X:int):int = X
ZjFOfRational(X:rational)<transacts>:float = 0.0
ZjFOfTwo(X:int, Y:int):int = X
ZjFOfTuple(X:tuple(rational, rational)):int = 0
ZjFNamed(X:int, ?Y:int = 0):int = X
ZjFNamedOther(X:rational, ?Z:int = 0):int = 0
ZjFOfIntAgain(X:int):int = X
ZjFOnlyNamed(?Y:int = 0):int = Y
ZjFOnlyNamedOther(?Z:int = 0):int = Z
ZjFOfArray(X:[]int):int = 0
ZjFNamedAgain(X:int, ?Y:int = 0):int = X
ZjFDecides(X:int)<transacts><decides>:int = X
ZjFComputes(X:int)<computes>:int = X

# Functions with type variables
ZjGeneric(X:t where t:type):t = X
ZjGenericOfInt(X:int):int = X
ZjGenericAgain(X:u where u:type):u = X
ZjGenericSubtype(X:t where t:subtype(int)):t = X
ZjGenericOfRational(X:rational):rational = X
ZjGenericComparable(X:t where t:subtype(comparable)):t = X
ZjGenericOfIntAgain(X:int):int = X
ZjGenericArray(X:[]t where t:type):[]t = X
ZjGenericOfArray(X:[]int):[]int = X
ZjGenericTwo(X:t, Y:u where t:type, u:type):t = X
ZjGenericTwoSame(X:t, Y:t where t:type):t = X
ZjExplicit(t:type, X:t):t = X
ZjExplicitOfInt(u:type, X:int):int = X
ZjExplicitBound(t:subtype(int), X:t):t = X
ZjExplicitOnly(t:type):int = 0
ZjGenericFalse(X:false):int = 0
ZjGenericSubtypeAgain(X:t where t:subtype(int)):t = X
ZjGenericAny(X:any):any = X
ZjGenericThird(X:t where t:type):t = X

# The join of two classes, which is not handled: whether a class is castable or concrete says whether the join is a flow type. The comment of a pair is the join the legacy compiler gives.

zjc_root := class{}
zjc_left := class(zjc_root){}
zjc_right := class(zjc_root){}
zjc_leaf := class(zjc_left){}
zjc_alone := class{}
zjc_iface := interface{}
zjc_sub_iface := interface(zjc_iface){}
zjc_other_iface := interface{}
zjc_one := class(zjc_iface){}
zjc_two := class(zjc_iface){}
zjc_sub_one := class(zjc_sub_iface){}
zjc_sub_two := class(zjc_sub_iface){}
zjc_both_a := class(zjc_iface, zjc_other_iface){}
zjc_both_b := class(zjc_iface, zjc_other_iface){}
zjc_root_iface_a := class(zjc_root, zjc_iface){}
zjc_root_iface_b := class(zjc_root, zjc_iface){}
zjc_impl_root := class(zjc_iface){}
zjc_impl_left := class(zjc_impl_root){}
zjc_impl_right := class(zjc_impl_root){}
zjc_abstract := class<abstract>{}
zjc_concrete := class<concrete>(zjc_abstract){}
zjc_castable := class<castable>{}
zjc_castable_left := class(zjc_castable){}
zjc_castable_right := class(zjc_castable){}
zjc_unique := class<unique>{}
zjc_unique_left := class<unique>(zjc_unique){}
zjc_unique_other := class<unique>{}
zjc_data := class{V:int}
zjc_data_left := class(zjc_data){}
zjc_data_right := class(zjc_data){}
zjc_struct := struct{V:int = 0}
zjc_other_struct := struct{V:int = 0}
zjc_param(t:type) := class{}
zjc_param_iface(t:type) := interface{}
zjc_of_param_int := class(zjc_param_iface(int)){}
zjc_of_param_float := class(zjc_param_iface(float)){}

# The class the other inherits from
ZjcRoot:?zjc_root = false
ZjcLeft:?zjc_left = false
# zjc_root, the nearest class both inherit from
ZjcRight:?zjc_right = false
# zjc_root: the chains are of other lengths
ZjcLeaf:?zjc_leaf = false
# zjc_left
ZjcLeftAgain:?zjc_left = false
# No common class and no common interface: any, as a flow type if both are castable or both concrete
ZjcAlone:?zjc_alone = false
ZjcRootAgain:?zjc_root = false

# zjc_iface: the interface of the class
ZjcIface:?zjc_iface = false
ZjcOne:?zjc_one = false
# zjc_iface, the one interface both implement
ZjcTwo:?zjc_two = false
# zjc_sub_iface: its super interface is taken out of the common ones
ZjcSubOne:?zjc_sub_one = false
ZjcSubTwo:?zjc_sub_two = false
# zjc_iface
ZjcOneAgain:?zjc_one = false
# zjc_iface, of an interface and its super interface
ZjcSubIface:?zjc_sub_iface = false
ZjcIfaceAgain:?zjc_iface = false
# No common interface
ZjcOtherIface:?zjc_other_iface = false

# Two common interfaces and no common class: any
ZjcBothA:?zjc_both_a = false
ZjcBothB:?zjc_both_b = false
# A common class that does not implement the one common interface: any
ZjcRootIfaceA:?zjc_root_iface_a = false
ZjcRootIfaceB:?zjc_root_iface_b = false
# zjc_impl_root, the common class, which implements the common interface
ZjcImplLeft:?zjc_impl_left = false
ZjcImplRight:?zjc_impl_right = false

# zjc_abstract: it is not concrete and zjc_concrete is, so the constraints are those of the join
ZjcAbstract:?zjc_abstract = false
ZjcConcrete:?zjc_concrete = false
# zjc_castable
ZjcCastableLeft:?zjc_castable_left = false
ZjcCastableRight:?zjc_castable_right = false
# No common class: any, and both are castable, so a flow type
ZjcCastable:?zjc_castable = false
ZjcCastableAlone:?zjc_alone = false

# zjc_unique
ZjcUnique:?zjc_unique = false
ZjcUniqueLeft:?zjc_unique_left = false
# comparable: no common class and both are comparable
ZjcUniqueOther:?zjc_unique_other = false
# any
ZjcUniqueAlone:?zjc_alone = false

# zjc_data, which is not concrete as neither class is
ZjcDataLeft:?zjc_data_left = false
ZjcDataRight:?zjc_data_right = false

# Structs: comparable
ZjcStruct:?zjc_struct = false
ZjcOtherStruct:?zjc_other_struct = false
# A struct and a class
ZjcStructRoot:?zjc_root = false

# Instances of one parametric class with other arguments: the instance of the joined arguments
ZjcParamInt:?zjc_param(int) = false
ZjcParamRational:?zjc_param(rational) = false
ZjcParamFloat:?zjc_param(float) = false
# Classes of two instances of one parametric interface
ZjcOfParamInt:?zjc_of_param_int = false
ZjcOfParamFloat:?zjc_of_param_float = false

# Classes in other types
ZjcArrayLeft:[]zjc_left = array{}
ZjcArrayRight:[]zjc_right = array{}
ZjcTupleLeft:?tuple(zjc_left, int) = false
ZjcTupleRight:?tuple(zjc_right, rational) = false
ZjcSubtypeLeft:?subtype(zjc_left) = false
ZjcSubtypeRight:?subtype(zjc_right) = false
ZjcCastableSubtypeLeft:?castable_subtype(zjc_castable_left) = false
ZjcCastableSubtypeRight:?castable_subtype(zjc_castable_right) = false
ZjcFunctionLeft:?type{_(:zjc_left):zjc_left} = false
ZjcFunctionRight:?type{_(:zjc_right):zjc_right} = false
ZjcClassInt:?int = false
ZjcClassLeft:?zjc_left = false
ZjcClassComparable:?comparable = false
ZjcClassUnique:?zjc_unique = false
ZjcClassAny:?any = false

# Functions
ZjcFLeft(X:zjc_left):zjc_left = X
ZjcFRight(X:zjc_right):zjc_right = X
ZjcFVariable(X:t where t:subtype(zjc_root)):t = X
ZjcFRoot(X:zjc_root):zjc_root = X
ZjcFCastable(X:t where t:castable_subtype(zjc_castable)):t = X
ZjcFCastableRoot(X:zjc_castable):zjc_castable = X

# A function that declares no return type: its return types are flow types to the legacy compiler, and its join and meet with the function before and after it are not handled.
ZjFlowAny(X:any):any = X
zj_flow(t:type) := class{}
ZjFlowAnyAgain(X:any):any = X
