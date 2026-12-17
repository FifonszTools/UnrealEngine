# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The join of two classes where whether each is castable and concrete says what it is: `semacompare Main` lists the join and the meet of each data definition with the next one and of each function with the next one, as in `028_JoinMeet.verse`. The join is the class, the interface, `comparable` or `any` the two have in common where it is castable and concrete exactly where both are; else the legacy compiler makes a flow type, which the queries do not handle. The pairs here are of the first kind. The order of the definitions is what is compared, so a definition is only ever added at the end of the file. Every fact `semacompare Main` lists of this file is expected to be `same`.

zc_root := class{}
zc_left := class(zc_root){}
zc_right := class(zc_root){}
zc_open := class{V:int}
zc_open_left := class(zc_open){}
zc_open_right := class(zc_open){}
zc_filled := class(zc_open){V<override>:int = 1}
zc_filled_leaf := class(zc_filled){}
zc_gap := class(zc_root){V:int}
zc_bridge := class(zc_gap){V<override>:int = 1}
zc_bridge_leaf := class(zc_bridge){}
zc_marked := class<concrete>(zc_root){W:int = 0}
zc_abstract := class<abstract>{}
zc_of_abstract := class(zc_abstract){}
zc_iface := interface{}
zc_impl := class(zc_iface){}
zc_impl_open := class(zc_iface){V:int}
zc_iface_data := interface{W:int}
zc_impl_data := class(zc_iface_data){W<override>:int = 0}
zc_impl_data_open := class(zc_iface_data){}
zc_struct := struct{V:int = 0}
zc_struct_open := struct{V:int}

# Concrete classes and the concrete class they inherit from: zc_root
ZcRoot:?zc_root = false
ZcLeft:?zc_left = false
ZcRight:?zc_right = false
ZcRootAgain:?zc_root = false
# A struct with a member that has no value is neither castable nor concrete: its join with a class is `any` with no constraint
ZcStructOpen:?zc_struct_open = false

# Classes that are not concrete, as the class they inherit from has a member with no value: zc_open
ZcOpen:?zc_open = false
ZcOpenLeft:?zc_open_left = false
ZcOpenRight:?zc_open_right = false
# A class that overrides the member with a value is concrete, and the join with one that is not is the class that is not
ZcFilled:?zc_filled = false
ZcOpenAgain:?zc_open = false
# What inherits the override is concrete too: zc_filled
ZcFilledLeaf:?zc_filled_leaf = false
ZcFilledAgain:?zc_filled = false
ZcOpenLeftAgain:?zc_open_left = false
ZcStructOpenAgain:?zc_struct_open = false

# zc_root, which is concrete: zc_bridge is concrete only by what its member overrides, and so is what inherits from it
ZcBridge:?zc_bridge = false
ZcLeftAgain:?zc_left = false
ZcBridgeLeaf:?zc_bridge_leaf = false
ZcMarked:?zc_marked = false
ZcBridgeAgain:?zc_bridge = false
ZcRootThird:?zc_root = false
# zc_gap, which is not concrete, with the class that fills it: zc_gap
ZcStructOpenThird:?zc_struct_open = false
ZcGap:?zc_gap = false
ZcBridgeThird:?zc_bridge = false
ZcStructOpenFourth:?zc_struct_open = false

# An abstract class is not concrete, and what inherits from it is
ZcAbstract:?zc_abstract = false
ZcOfAbstract:?zc_of_abstract = false
ZcAbstractAgain:?zc_abstract = false
ZcStructOpenFifth:?zc_struct_open = false

# No interface is concrete: the interface of a class, and the one interface of a concrete class and one that is not
ZcIface:?zc_iface = false
ZcImpl:?zc_impl = false
ZcImplOpen:?zc_impl_open = false
ZcIfaceAgain:?zc_iface = false
ZcStructOpenSixth:?zc_struct_open = false
# A class is concrete where it overrides the data member of its interface with a value
ZcIfaceData:?zc_iface_data = false
ZcImplData:?zc_impl_data = false
ZcImplDataOpen:?zc_impl_data_open = false
ZcIfaceDataAgain:?zc_iface_data = false

# No struct and no instance of a parametric class is castable: zjc_param of `028_JoinMeet.verse` is concrete, and fn_pair of `004_Functions.verse` has members with no value
ZcStructOpenSeventh:?zc_struct_open = false
ZcStruct:?zc_struct = false
ZcParamOpen:?fn_pair(logic, float) = false
ZcParam:?zjc_param(logic) = false
ZcStructOpenEighth:?zc_struct_open = false
ZcImplOpenAgain:?zc_impl_open = false
ZcParamOpenAgain:?fn_pair(float, int) = false
ZcOpenThird:?zc_open = false

# Inside other types
ZcArrayLeft:[]zc_left = array{}
ZcArrayRight:[]zc_right = array{}
ZcMapOpenLeft:[int]zc_open_left = map{}
ZcMapFilled:[int]zc_filled = map{}
ZcTupleBridge:tuple(?zc_bridge, int) = (false, 0)
ZcTupleLeft:tuple(?zc_left, int) = (false, 0)

# Functions: the join of the parameters is in the meet, the join of the results in the join
ZcFRoot(X:zc_left):?zc_root = false
ZcFLeft(X:zc_root):?zc_left = false
ZcFBridge(X:zc_bridge):?zc_right = false
ZcFStruct(X:zc_struct_open):?zc_struct_open = false
ZcFOpen(X:zc_open_left):?zc_filled = false
ZcFOpenRight(X:zc_open_right):?zc_open = false
# A type variable whose bound is castable, with the class of the bound
ZcFCastable(X:t where t:castable_subtype(zc_open)):void = {}
ZcFOpenClass(X:zc_open):void = {}
ZcFCastableAgain(X:t where t:castable_subtype(zc_open)):void = {}
