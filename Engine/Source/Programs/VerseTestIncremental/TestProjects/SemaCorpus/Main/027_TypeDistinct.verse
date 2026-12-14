# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Whether two types are distinct, that is no value is of both: `semacompare Main` asks it of the parameters of each function and of the next one as `params distinct`, and of the type of each data definition and of the next one as `distinct`. The order of the definitions is what is compared, so a definition is only ever added at the end of the file. Every fact `semacompare Main` lists of this file is expected to be `same`.

ds_base := class{}
ds_derived := class(ds_base){}
ds_other := class{}
ds_unique := class<unique>{}
ds_unique_derived := class(ds_unique){}
ds_unique_iface := interface<unique>{}
ds_impl_unique := class(ds_unique_iface){}
ds_sub_unique_iface := interface(ds_unique_iface){}
ds_deep_impl_unique := class(ds_base, ds_sub_unique_iface){}
ds_by_qualified := class<(/Verse.org/Verse:)unique>{}
ds_iface := interface{}
ds_sub_iface := interface(ds_iface){}
ds_other_iface := interface{}
ds_impl := class(ds_iface){}
ds_struct := struct<computes>{V:int = 0}
ds_other_struct := struct<computes>{V:int = 0}
ds_struct_of_class := struct{V:ds_base = ds_base{}}
ds_struct_of_unique := struct{V:ds_unique = ds_unique{}}
ds_struct_of_array := struct<computes>{V:[]int = array{}}
ds_struct_of_struct := struct<computes>{V:ds_struct = ds_struct{}}
ds_struct_of_struct_of_class := struct{A:int = 0, V:ds_struct_of_class = ds_struct_of_class{}}
ds_struct_of_function := struct{V:type{_():int}}
ds_empty_struct := struct<computes>{}
ds_enum := enum{One, Two}
ds_other_enum := enum{One, Two}
ds_alias := ds_base
ds_struct_alias := ds_struct
ds_param(t:type) := class{}
ds_param_unique(t:type) := class<unique>{}
ds_computes := class<computes>{}
ds_computes_derived := class<computes>(ds_computes){}
ds_computes_other := class<computes>{}

# What answers before the kinds are looked at: one type, any and void, comparable, a type variable, false
DsFirst1(X:int):void = {}
DsFirst2(X:int):void = {}
DsFirst3(X:any):void = {}
DsFirst4(X:int):void = {}
DsFirst5(X:void):void = {}
DsFirst6(X:ds_base):void = {}
DsFirst7(X:any):void = {}
DsFirst8(X:void):void = {}
DsFirst9(X:comparable):void = {}
DsFirst10(X:any):void = {}
DsFirst11(X:false):void = {}
DsFirst12(X:void):void = {}
DsFirst13(X:t where t:type):void = {}
DsFirst14(X:int):void = {}
DsFirst15(X:t where t:subtype(ds_base)):void = {}
DsFirst16(X:ds_other):void = {}
DsFirst17(X:[]t where t:type):void = {}
DsFirst18(X:int):void = {}
DsFirst19(X:t where t:type):void = {}
DsFirst20(X:comparable):void = {}
DsFirst21(X:t where t:subtype(comparable)):void = {}
DsFirst22(X:comparable):void = {}
DsFirst23(X:t where t:subtype(ds_base)):void = {}
DsFirst24(X:comparable):void = {}
DsFirst25(X:[]t where t:type):void = {}
DsFirst26(X:comparable):void = {}
DsFirst27(X:?t where t:subtype(comparable)):void = {}
DsFirst28(X:false):void = {}
DsFirst29(X:int):void = {}
DsFirst30(X:false):void = {}
DsFirst31(X:ds_base):void = {}
DsFirst32(X:false):void = {}
DsFirst33(X:t where t:type):void = {}
DsFirst34(X:false):void = {}
DsFirst35(X:comparable):void = {}
DsFirst36(X:false):void = {}
DsFirst37(X:false):void = {}

# comparable against each kind: distinct from what is not comparable
DsCmp1(X:comparable):void = {}
DsCmp2(X:int):void = {}
DsCmp3(X:comparable):void = {}
DsCmp4(X:float):void = {}
DsCmp5(X:comparable):void = {}
DsCmp6(X:rational):void = {}
DsCmp7(X:comparable):void = {}
DsCmp8(X:logic):void = {}
DsCmp9(X:comparable):void = {}
DsCmp10(X:char):void = {}
DsCmp11(X:comparable):void = {}
DsCmp12(X:char32):void = {}
DsCmp13(X:comparable):void = {}
DsCmp14(X:string):void = {}
DsCmp15(X:comparable):void = {}
DsCmp16(X:type):void = {}
DsCmp17(X:comparable):void = {}
DsCmp18(X:subtype(ds_base)):void = {}
DsCmp19(X:comparable):void = {}
DsCmp20(X:?int):void = {}
DsCmp21(X:comparable):void = {}
DsCmp22(X:?ds_base):void = {}
DsCmp23(X:comparable):void = {}
DsCmp24(X:?ds_unique):void = {}
DsCmp25(X:comparable):void = {}
DsCmp26(X:[]int):void = {}
DsCmp27(X:comparable):void = {}
DsCmp28(X:[]ds_base):void = {}
DsCmp29(X:comparable):void = {}
DsCmp30(X:[][]int):void = {}
DsCmp31(X:comparable):void = {}
DsCmp32(X:[int]int):void = {}
DsCmp33(X:comparable):void = {}
DsCmp34(X:[int]ds_base):void = {}
DsCmp35(X:comparable):void = {}
DsCmp36(X:[ds_unique]int):void = {}
DsCmp37(X:comparable):void = {}
DsCmp38(X:generator(int)):void = {}
DsCmp39(X:comparable):void = {}
DsCmp40(X:type{_():int}):void = {}
DsCmp41(X:comparable):void = {}
DsCmp42(X:tuple(int, float)):void = {}
DsCmp43(X:comparable):void = {}
DsCmp44(X:tuple(int, ds_base)):void = {}
DsCmp45(X:comparable):void = {}
DsCmp46(X:tuple(int, tuple(int, ds_base))):void = {}
DsCmp47(X:comparable):void = {}
DsCmp48(X:tuple()):void = {}
DsCmp49(X:comparable):void = {}
DsCmp50(X:type{V:int where 0 <= V, V <= 10}):void = {}
DsCmp51(X:comparable):void = {}
DsCmp52(X:type{V:float where 0.25 <= V, V <= 1.0}):void = {}
DsCmp53(X:comparable):void = {}
DsCmp54(X:ds_enum):void = {}
DsCmp55(X:comparable):void = {}
DsCmp56(X:int, Y:int):void = {}
DsCmp57(X:comparable):void = {}
DsCmp58(X:int, Y:ds_base):void = {}
DsCmp59(X:comparable):void = {}
DsCmp60(?X:int):void = {}
DsCmp61(X:comparable):void = {}
DsCmp62(?X:ds_base):void = {}
DsCmp63(X:comparable):void = {}
DsCmp64():void = {}
DsCmp65(X:comparable):void = {}

# comparable against classes and interfaces: a class is comparable where `unique` is among the specifiers of the class, of a super class or of a super interface, by its name
DsCmpClass1(X:comparable):void = {}
DsCmpClass2(X:ds_base):void = {}
DsCmpClass3(X:comparable):void = {}
DsCmpClass4(X:ds_derived):void = {}
DsCmpClass5(X:comparable):void = {}
DsCmpClass6(X:ds_unique):void = {}
DsCmpClass7(X:comparable):void = {}
DsCmpClass8(X:ds_unique_derived):void = {}
DsCmpClass9(X:comparable):void = {}
DsCmpClass10(X:ds_unique_iface):void = {}
DsCmpClass11(X:comparable):void = {}
DsCmpClass12(X:ds_impl_unique):void = {}
DsCmpClass13(X:comparable):void = {}
DsCmpClass14(X:ds_sub_unique_iface):void = {}
DsCmpClass15(X:comparable):void = {}
DsCmpClass16(X:ds_deep_impl_unique):void = {}
DsCmpClass17(X:comparable):void = {}
DsCmpClass18(X:ds_by_qualified):void = {}
DsCmpClass19(X:comparable):void = {}
DsCmpClass20(X:ds_iface):void = {}
DsCmpClass21(X:comparable):void = {}
DsCmpClass22(X:ds_impl):void = {}
DsCmpClass23(X:comparable):void = {}
DsCmpClass24(X:ds_alias):void = {}
DsCmpClass25(X:comparable):void = {}
DsCmpClass26(X:ds_param(int)):void = {}
DsCmpClass27(X:comparable):void = {}
DsCmpClass28(X:ds_param_unique(int)):void = {}
DsCmpClass29(X:comparable):void = {}

# comparable against structs: a struct is comparable where the type of each of its members is
DsCmpStruct1(X:comparable):void = {}
DsCmpStruct2(X:ds_struct):void = {}
DsCmpStruct3(X:comparable):void = {}
DsCmpStruct4(X:ds_struct_of_class):void = {}
DsCmpStruct5(X:comparable):void = {}
DsCmpStruct6(X:ds_struct_of_unique):void = {}
DsCmpStruct7(X:comparable):void = {}
DsCmpStruct8(X:ds_struct_of_array):void = {}
DsCmpStruct9(X:comparable):void = {}
DsCmpStruct10(X:ds_struct_of_struct):void = {}
DsCmpStruct11(X:comparable):void = {}
DsCmpStruct12(X:ds_struct_of_struct_of_class):void = {}
DsCmpStruct13(X:comparable):void = {}
DsCmpStruct14(X:ds_struct_of_function):void = {}
DsCmpStruct15(X:comparable):void = {}
DsCmpStruct16(X:ds_empty_struct):void = {}
DsCmpStruct17(X:comparable):void = {}
DsCmpStruct18(X:ds_struct_alias):void = {}
DsCmpStruct19(X:comparable):void = {}
DsCmpStruct20(X:[]ds_struct):void = {}
DsCmpStruct21(X:comparable):void = {}
DsCmpStruct22(X:[]ds_struct_of_class):void = {}
DsCmpStruct23(X:comparable):void = {}
DsCmpStruct24(X:?ds_struct_of_class):void = {}
DsCmpStruct25(X:comparable):void = {}

# Types `true` is a value of are not distinct from one another: functions, maps, arrays, generators, logic, options, true, the empty tuple
DsTrue1(X:type{_():int}):void = {}
DsTrue2(X:[int]int):void = {}
DsTrue3(X:[]int):void = {}
DsTrue4(X:generator(int)):void = {}
DsTrue5(X:logic):void = {}
DsTrue6(X:?int):void = {}
DsTrue7(X:true):void = {}
DsTrue8():void = {}
DsTrue9(X:type{_(:int):int}):void = {}
DsTrue10(X:[]float):void = {}
DsTrue11(X:?ds_base):void = {}
DsTrue12(X:logic):void = {}
DsTrue13(X:[float]int):void = {}
DsTrue14(X:true):void = {}
DsTrue15(X:type{_():int}):void = {}
DsTrue16():void = {}
DsTrue17(X:int):void = {}
DsTrue18(X:logic):void = {}
DsTrue19(X:int):void = {}
DsTrue20(X:[]int):void = {}
DsTrue21(X:ds_base):void = {}
DsTrue22(X:?ds_base):void = {}
DsTrue23(X:ds_enum):void = {}
DsTrue24(X:true):void = {}
DsTrue25(X:float):void = {}
DsTrue26(X:type{_():int}):void = {}
DsTrue27(X:ds_struct):void = {}
DsTrue28(X:[int]int):void = {}
DsTrue29(X:char):void = {}
DsTrue30(X:generator(int)):void = {}
DsTrue31(X:int):void = {}

# A tuple of two against the kinds: a function, a map and an array by their elements, logic and an option by the number of elements, a tuple element by element
DsTuple1(X:int, Y:int):void = {}
DsTuple2(X:type{_():int}):void = {}
DsTuple3(X:int, Y:int):void = {}
DsTuple4(X:[int]int):void = {}
DsTuple5(X:int, Y:int):void = {}
DsTuple6(X:[int]float):void = {}
DsTuple7(X:int, Y:int):void = {}
DsTuple8(X:[float]int):void = {}
DsTuple9(X:int, Y:int):void = {}
DsTuple10(X:[]int):void = {}
DsTuple11(X:int, Y:int):void = {}
DsTuple12(X:[]float):void = {}
DsTuple13(X:int, Y:int):void = {}
DsTuple14(X:[]any):void = {}
DsTuple15(X:int, Y:int):void = {}
DsTuple16(X:logic):void = {}
DsTuple17(X:int, Y:int):void = {}
DsTuple18(X:?int):void = {}
DsTuple19(X:int, Y:int):void = {}
DsTuple20(X:tuple(int, int)):void = {}
DsTuple21(X:int, Y:int):void = {}
DsTuple22(X:int):void = {}
DsTuple23(X:int, Y:int):void = {}
DsTuple24(X:ds_base):void = {}
DsTuple25(X:int, Y:int):void = {}
DsTuple26(X:ds_enum):void = {}
DsTuple27(X:int, Y:int):void = {}
DsTuple28(X:type):void = {}
DsTuple29(X:int, Y:int):void = {}
DsTuple30(X:comparable):void = {}
DsTuple31(X:int, Y:int):void = {}
DsTuple32(X:int, Y:float):void = {}
DsTuple33(X:int, Y:int):void = {}
DsTuple34(X:float, Y:int):void = {}
DsTuple35(X:int, Y:int):void = {}
DsTuple36(X:int, Y:int, Z:int):void = {}
DsTuple37(X:int, Y:int):void = {}
DsTuple38(X:int, Y:any):void = {}
DsTuple39(X:int, Y:int):void = {}
DsTuple40(X:rational, Y:int):void = {}
DsTuple41(X:int, Y:int):void = {}
DsTuple42(X:tuple(int, int), Y:int):void = {}
DsTuple43(X:int, Y:int):void = {}
DsTuple44(X:t, Y:int where t:type):void = {}
DsTuple45(X:int, Y:int):void = {}
DsTuple46():void = {}
DsTuple47(X:int, Y:int):void = {}

# A tuple of one: logic and an option of an int are not distinct from it
DsTupleOne1(X:tuple(int)):void = {}
DsTupleOne2(X:logic):void = {}
DsTupleOne3(X:tuple(int)):void = {}
DsTupleOne4(X:?int):void = {}
DsTupleOne5(X:tuple(int)):void = {}
DsTupleOne6(X:?float):void = {}
DsTupleOne7(X:tuple(int)):void = {}
DsTupleOne8(X:?rational):void = {}
DsTupleOne9(X:tuple(int)):void = {}
DsTupleOne10(X:tuple(float)):void = {}
DsTupleOne11(X:tuple(int)):void = {}
DsTupleOne12(X:tuple(rational)):void = {}
DsTupleOne13(X:tuple(int)):void = {}
DsTupleOne14(X:[]int):void = {}
DsTupleOne15(X:tuple(int)):void = {}
DsTupleOne16(X:[]float):void = {}
DsTupleOne17(X:tuple(int)):void = {}
DsTupleOne18(X:[int]int):void = {}
DsTupleOne19(X:tuple(int)):void = {}
DsTupleOne20(X:int):void = {}
DsTupleOne21(X:tuple(int)):void = {}
DsTupleOne22(X:tuple(int)):void = {}
DsTupleOne23(X:tuple(int)):void = {}

# Tuples with classes: distinct where an element is
DsTupleClass1(X:ds_base, Y:int):void = {}
DsTupleClass2(X:ds_other, Y:int):void = {}
DsTupleClass3(X:ds_derived, Y:int):void = {}
DsTupleClass4(X:ds_base, Y:int):void = {}
DsTupleClass5(X:ds_iface, Y:int):void = {}
DsTupleClass6(X:ds_struct, Y:int):void = {}
DsTupleClass7(X:ds_other_struct, Y:int):void = {}
DsTupleClass8(X:ds_struct, Y:float):void = {}
DsTupleClass9(X:ds_struct, Y:int):void = {}
DsTupleClass10(X:ds_enum, Y:ds_base):void = {}
DsTupleClass11(X:ds_enum, Y:ds_derived):void = {}
DsTupleClass12(X:ds_other_enum, Y:ds_derived):void = {}
DsTupleClass13(X:[]ds_base):void = {}
DsTupleClass14(X:ds_base, Y:ds_other):void = {}
DsTupleClass15(X:[]ds_other):void = {}
DsTupleClass16(X:[int]ds_base):void = {}
DsTupleClass17(X:ds_derived, Y:ds_base):void = {}
DsTupleClass18(X:[int]ds_other):void = {}

# Named parameters: not distinct where both have a default value, else distinct by their names and then by their types; against a tuple, as the tuple of it
DsNamed1(?X:int):void = {}
DsNamed2(?X:float):void = {}
DsNamed3(?X:int = 0):void = {}
DsNamed4(?X:float = 0.0):void = {}
DsNamed5(?X:int):void = {}
DsNamed6(?Y:int):void = {}
DsNamed7(?X:int = 0):void = {}
DsNamed8(?Y:int = 0):void = {}
DsNamed9(?X:int):void = {}
DsNamed10(?X:int = 0):void = {}
DsNamed11(?X:float):void = {}
DsNamed12(?Y:int = 0):void = {}
DsNamed13(?X:rational):void = {}
DsNamed14(?X:int):void = {}
DsNamed15(X:int):void = {}
DsNamed16(?X:int):void = {}
DsNamed17():void = {}
DsNamed18(?X:int = 0):void = {}
DsNamed19(X:int):void = {}
DsNamed20(?X:int = 0):void = {}
DsNamed21(X:[]int):void = {}
DsNamed22(?X:int):void = {}
DsNamed23(X:ds_base):void = {}
DsNamed24(?X:ds_base):void = {}
DsNamed25(?X:ds_other):void = {}
DsNamed26(?X:ds_derived):void = {}
DsNamed27(?X:ds_base = ds_base{}):void = {}
DsNamed28(?X:ds_other = ds_other{}):void = {}
DsNamed29(?X:int, ?Y:int):void = {}
DsNamed30(?X:int):void = {}
DsNamed31(?X:int, ?Y:int = 0):void = {}
DsNamed32(?X:int):void = {}
DsNamed33(?Y:int):void = {}
DsNamed34(?X:int, ?Y:int = 0):void = {}
DsNamed35(?Y:int = 0):void = {}
DsNamed36(?X:int = 0, ?Y:int = 0):void = {}
DsNamed37(?X:float = 0.0):void = {}
DsNamed38(?X:int = 0, ?Y:int):void = {}
DsNamed39(?X:float, ?Y:int):void = {}
DsNamed40(?X:int, ?Y:int):void = {}
DsNamed41(?Y:int, ?X:int):void = {}
DsNamed42(?X:int, ?Y:float):void = {}
DsNamed43(?Z:int = 0):void = {}
DsNamed44(?X:int = 0, ?Y:int = 0):void = {}
DsNamed45():void = {}
DsNamed46(A:int, ?X:int):void = {}
DsNamed47(A:int, ?X:int = 0):void = {}
DsNamed48(A:float, ?X:int = 0):void = {}
DsNamed49(A:float, ?X:int):void = {}
DsNamed50(A:int, ?X:float):void = {}
DsNamed51(A:int, B:int, ?X:int):void = {}
DsNamed52(A:int, ?X:int):void = {}
DsNamed53(A:int):void = {}
DsNamed54(A:int, ?X:int = 0):void = {}
DsNamed55(A:int):void = {}
DsNamed56(A:int, ?X:int = 0):void = {}
DsNamed57(A:int, B:int):void = {}
DsNamed58(A:int, B:int, ?X:int = 0):void = {}
DsNamed59(A:int, B:int):void = {}
DsNamed60(A:int, B:float, ?X:int = 0):void = {}
DsNamed61(A:tuple(int, int), ?X:int = 0):void = {}
DsNamed62(A:int, B:int, ?X:int = 0):void = {}
DsNamed63(A:[]int, ?X:int = 0):void = {}
DsNamed64(A:int, B:int, ?X:int = 0):void = {}
DsNamed65(A:[]int):void = {}
DsNamed66(A:int, ?X:int, ?Y:int = 0):void = {}
DsNamed67(A:int, ?X:int):void = {}
DsNamed68(A:int, ?Y:int):void = {}
DsNamed69(A:int, ?X:int, ?Y:int = 0):void = {}
DsNamed70(A:int, ?X:float, ?Y:int = 0):void = {}

# Classes: not distinct where one is the other or below it; an interface is distinct from no class and from no interface; a struct only from itself not
DsClass1(X:ds_base):void = {}
DsClass2(X:ds_derived):void = {}
DsClass3(X:ds_other):void = {}
DsClass4(X:ds_base):void = {}
DsClass5(X:ds_alias):void = {}
DsClass6(X:ds_derived):void = {}
DsClass7(X:ds_alias):void = {}
DsClass8(X:ds_other):void = {}
DsClass9(X:ds_impl):void = {}
DsClass10(X:ds_iface):void = {}
DsClass11(X:ds_base):void = {}
DsClass12(X:ds_other_iface):void = {}
DsClass13(X:ds_iface):void = {}
DsClass14(X:ds_sub_iface):void = {}
DsClass15(X:ds_impl):void = {}
DsClass16(X:ds_other_iface):void = {}
DsClass17(X:ds_unique_iface):void = {}
DsClass18(X:ds_unique):void = {}
DsClass19(X:ds_unique_derived):void = {}
DsClass20(X:ds_base):void = {}
DsClass21(X:ds_unique):void = {}
DsClass22(X:ds_struct):void = {}
DsClass23(X:ds_struct):void = {}
DsClass24(X:ds_other_struct):void = {}
DsClass25(X:ds_struct_alias):void = {}
DsClass26(X:ds_struct):void = {}
DsClass27(X:ds_base):void = {}
DsClass28(X:ds_struct):void = {}
DsClass29(X:ds_iface):void = {}
DsClass30(X:ds_empty_struct):void = {}
DsClass31(X:ds_struct_of_class):void = {}
DsClass32(X:ds_struct):void = {}
DsClass33(X:ds_enum):void = {}
DsClass34(X:ds_base):void = {}
DsClass35(X:int):void = {}
DsClass36(X:ds_iface):void = {}
DsClass37(X:int):void = {}
DsClass38(X:ds_struct):void = {}
DsClass39(X:ds_enum):void = {}
DsClass40(X:ds_iface):void = {}
DsClass41(X:float):void = {}
DsClass42(X:ds_base):void = {}
DsClass43(X:[]ds_base):void = {}
DsClass44(X:ds_iface):void = {}
DsClass45(X:?ds_iface):void = {}
DsClass46(X:ds_struct):void = {}
DsClass47(X:type):void = {}
DsClass48(X:ds_base):void = {}
DsClass49(X:subtype(ds_base)):void = {}
DsClass50(X:ds_iface):void = {}
DsClass51(X:ds_param(int)):void = {}
DsClass52(X:ds_param(int)):void = {}
DsClass53(X:ds_base):void = {}
DsClass54(X:ds_param_unique(int)):void = {}
DsClass55(X:ds_iface):void = {}
DsClass56(X:ds_param(int)):void = {}
DsClass57(X:ds_struct):void = {}
DsClass58(X:char):void = {}

# Types of types: distinct from every other kind, and from one another where both their lower and their upper types are
DsType1(X:type):void = {}
DsType2(X:type):void = {}
DsType3(X:subtype(ds_base)):void = {}
DsType4(X:subtype(ds_derived)):void = {}
DsType5(X:subtype(ds_other)):void = {}
DsType6(X:subtype(ds_base)):void = {}
DsType7(X:subtype(int)):void = {}
DsType8(X:subtype(float)):void = {}
DsType9(X:subtype(rational)):void = {}
DsType10(X:type):void = {}
DsType11(X:castable_subtype(ds_base)):void = {}
DsType12(X:subtype(ds_base)):void = {}
DsType13(X:castable_subtype(ds_other)):void = {}
DsType14(X:subtype(ds_iface)):void = {}
DsType15(X:subtype(ds_base)):void = {}
DsType16(X:subtype(ds_struct)):void = {}
DsType17(X:subtype(ds_other_struct)):void = {}
DsType18(X:subtype(ds_enum)):void = {}
DsType19(X:subtype(comparable)):void = {}
DsType20(X:subtype(ds_base)):void = {}
DsType21(X:subtype(any)):void = {}
DsType22(X:int):void = {}
DsType23(X:type):void = {}
DsType24(X:ds_base):void = {}
DsType25(X:subtype(ds_base)):void = {}
DsType26(X:type{_():int}):void = {}
DsType27(X:type):void = {}
DsType28(X:logic):void = {}
DsType29(X:subtype(logic)):void = {}
DsType30(X:ds_enum):void = {}
DsType31(X:subtype(ds_enum)):void = {}
DsType32(X:float):void = {}
DsType33(X:type):void = {}
DsType34(X:char):void = {}

# Enumerations, ints by their ranges, rational, floats by their ranges, and the kinds that are distinct from every other
DsNumber1(X:ds_enum):void = {}
DsNumber2(X:ds_enum):void = {}
DsNumber3(X:ds_other_enum):void = {}
DsNumber4(X:int):void = {}
DsNumber5(X:ds_enum):void = {}
DsNumber6(X:float):void = {}
DsNumber7(X:ds_enum):void = {}
DsNumber8(X:char):void = {}
DsNumber9(X:type{V:int where 0 <= V, V <= 10}):void = {}
DsNumber10(X:type{V:int where 20 <= V, V <= 30}):void = {}
DsNumber11(X:type{V:int where 5 <= V, V <= 25}):void = {}
DsNumber12(X:type{V:int where 0 <= V, V <= 10}):void = {}
DsNumber13(X:type{V:int where V >= 11}):void = {}
DsNumber14(X:type{V:int where 5 <= V, V <= 25}):void = {}
DsNumber15(X:type{V:int where V < 0}):void = {}
DsNumber16(X:type{V:int where 0 <= V, V <= 10}):void = {}
DsNumber17(X:int):void = {}
DsNumber18(X:type{V:int where V < 0}):void = {}
DsNumber19(X:rational):void = {}
DsNumber20(X:type{V:int where 0 <= V, V <= 10}):void = {}
DsNumber21(X:type{V:int where V > 5, V < 5}):void = {}
DsNumber22(X:int):void = {}
DsNumber23(X:type{V:int where V > 5, V < 5}):void = {}
DsNumber24(X:type{V:int where V > 5, V < 5}):void = {}
DsNumber25(X:rational):void = {}
DsNumber26(X:int):void = {}
DsNumber27(X:float):void = {}
DsNumber28(X:rational):void = {}
DsNumber29(X:rational):void = {}
DsNumber30(X:char):void = {}
DsNumber31(X:int):void = {}
DsNumber32(X:float):void = {}
DsNumber33(X:type{V:float where 0.25 <= V, V <= 1.0}):void = {}
DsNumber34(X:type{V:float where 2.0 <= V, V <= 3.0}):void = {}
DsNumber35(X:type{V:float where V >= 0.5}):void = {}
DsNumber36(X:type{V:float where 0.25 <= V, V <= 1.0}):void = {}
DsNumber37(X:type{V:float where V < 0.0}):void = {}
DsNumber38(X:type{V:float where V >= 0.5}):void = {}
DsNumber39(X:float):void = {}
DsNumber40(X:type{V:float where V < 0.0}):void = {}
DsNumber41(X:type{V:int where 0 <= V, V <= 10}):void = {}
DsNumber42(X:type{V:float where 0.25 <= V, V <= 1.0}):void = {}
DsNumber43(X:int):void = {}
DsNumber44(X:type{V:float where 2.0 <= V, V <= 3.0}):void = {}
DsNumber45(X:char):void = {}
DsNumber46(X:char32):void = {}
DsNumber47(X:char):void = {}
DsNumber48(X:char):void = {}
DsNumber49(X:int):void = {}
DsNumber50(X:char32):void = {}
DsNumber51(X:float):void = {}
DsNumber52(X:char):void = {}
DsNumber53(X:string):void = {}
DsNumber54(X:[]char):void = {}
DsNumber55(X:string):void = {}
DsNumber56(X:[]char32):void = {}
DsNumber57(X:type{V:int where V >= 11}):void = {}
DsNumber58(X:type{V:int where 20 <= V, V <= 30}):void = {}

# Overloads: the parameters of every two are distinct
DsOver(X:int):void = {}
DsOver(X:float):void = {}
DsOver(X:ds_struct):void = {}
DsOver(X:ds_enum):void = {}
DsOver(X:int, Y:int):void = {}
DsOver(X:ds_base):void = {}
DsOver(X:ds_other):void = {}
DsOver(X:logic):void = {}
DsOver(X:ds_other_struct):void = {}
DsOver(X:type{V:float where V < 0.0}, Y:int):void = {}
DsOver(?X:int):void = {}
DsOver(X:char):void = {}
DsOver(X:int, Y:int, Z:int):void = {}
DsOver(X:subtype(ds_base)):void = {}

# Data definitions: the types a value at the top of a module can be of
DsInt:int = 0
DsIntAgain:int = 0
DsFloat:float = 0.0
DsRational:rational = 0
DsIntThird:int = 0
DsLogic:logic = false
DsOption:?int = false
DsArray:[]int = array{}
DsString:string = ""
DsMap:[int]int = map{}
DsTuple:tuple(int, int) = (0, 0)
DsArrayAgain:[]int = array{}
DsTupleFloat:tuple(int, float) = (0, 0.0)
DsTupleAgain:tuple(int, int) = (0, 0)
DsMapFloat:[int]float = map{}
DsTupleThird:tuple(int, int) = (0, 0)
DsEnum:ds_enum = ds_enum.One
DsEnumAgain:ds_enum = ds_enum.Two
DsOtherEnum:ds_other_enum = ds_other_enum.One
DsComparable:comparable = 0
DsEnumThird:ds_enum = ds_enum.One
DsAny:any = 0
DsStruct:ds_struct = ds_struct{}
DsStructAgain:ds_struct = ds_struct{}
DsOtherStruct:ds_other_struct = ds_other_struct{}
DsComparableAgain:comparable = 0
DsStructThird:ds_struct = ds_struct{}
DsVoid:void = 0
DsEmptyStruct:ds_empty_struct = ds_empty_struct{}
DsStructOfArray:ds_struct_of_array = ds_struct_of_array{}
DsComparableThird:comparable = 0
DsStructOfStruct:ds_struct_of_struct = ds_struct_of_struct{}
DsStructAlias:ds_struct_alias = ds_struct{}
DsStructFourth:ds_struct = ds_struct{}
DsChar:char = 'a'
DsChar32:char32 = 0u61
DsCharAgain:char = 'a'
DsRange:type{V:int where 0 <= V, V <= 10} = 5
DsRangeHigh:type{V:int where 20 <= V, V <= 30} = 25
DsRangeAcross:type{V:int where 5 <= V, V <= 25} = 7
DsRationalAgain:rational = 0
DsFloatRange:type{V:float where 0.25 <= V, V <= 1.0} = 0.5
DsFloatRangeHigh:type{V:float where 2.0 <= V, V <= 3.0} = 2.5
DsFloatAgain:float = 0.0
DsClass:ds_computes = ds_computes{}
DsClassDerived:ds_computes_derived = ds_computes_derived{}
DsClassOther:ds_computes_other = ds_computes_other{}
DsClassAgain:ds_computes = ds_computes{}
DsClassComparable:comparable = 0
DsClassThird:ds_computes = ds_computes{}
DsClassStruct:ds_struct = ds_struct{}
DsClassFourth:ds_computes = ds_computes{}
DsClassAny:any = 0
