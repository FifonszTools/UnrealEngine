# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of a class over its members across its super types: final members, abstract functions, the data members of a `concrete` class, and the rules of a struct. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A member that is final has a value and is not overridden; one becomes final down the chain
cc_final_base := class{F<final>():void = {}, X<final>:int = 0, G():void = {}, Y:int = 0}
cc_final_leaf := class(cc_final_base){G<override><final>():void = {}, Y<override><final>:int = 1}
cc_final_last := class(cc_final_leaf){H():void = {}}
cc_final_i := interface{F<final>():void = {}, X<final>:int = 0}
cc_final_impl := class(cc_final_i){}
cc_final_s := struct{X<final>:int = 0}

# An abstract class may have functions with no body; a class that is not abstract implements each it has or inherits
cc_abs := class<abstract>{F():void, G():int, H():void = {}}
cc_abs_mid := class<abstract>(cc_abs){F<override>():void = {}}
cc_abs_leaf := class(cc_abs_mid){G<override>():int = 0}
cc_abs_last := class(cc_abs_leaf){}
cc_i := interface{M():void, N():int = 0}
cc_j := interface(cc_i){P():void}
cc_impl := class(cc_j){M<override>():void = {}, P<override>():void = {}}
cc_impl_leaf := class(cc_impl){}
cc_abs_i := class<abstract>(cc_j){}
cc_abs_i_leaf := class(cc_abs_i){M<override>():void = {}, P<override>():void = {}}
cc_twice := class(cc_i, cc_j){M<override>():void = {}, P<override>():void = {}}
cc_over_i := interface{O(X:int):void, O(X:float):void}
cc_over := class(cc_over_i){O<override>(X:int):void = {}, O<override>(X:float):void = {}}
cc_abs_con := class<abstract>{K:int}

# A class with `concrete` has a value for each data member, its own or one that overrides it
cc_con := class<concrete>{A:int = 0, var B:int = 0}
cc_con_base := class{C:int, D:int = 0}
cc_con_leaf := class<concrete>(cc_con_base){C<override>:int = 1}
cc_con_last := class<concrete>(cc_con_leaf){E:int = 2}
cc_con_i := interface{I:int, J:int = 0}
cc_con_impl := class(cc_con_i){I<override>:int = 0}
cc_con_impl_leaf := class<concrete>(cc_con_impl){}
cc_con_direct := class<concrete>(cc_con_i){I<override>:int = 0}
cc_con_abs_leaf := class<concrete>(cc_abs_con){K<override>:int = 0}
cc_not_con := class(cc_con_last){M:int}

# A struct has data that is no `var`, a value for each if it is `concrete`, and no data member that has the struct
cc_s_in := struct{A:int = 0, B:int}
cc_s_out := struct<concrete>{C:?cc_s_in = false, D:int = 0}
cc_s_holds := struct{E:cc_s_in, F:[]cc_s_in, G:?cc_s_out}
cc_s_tuple := struct{T:tuple(int, cc_s_in), M:[int]cc_s_tuple}
cc_s_class := class{S:?cc_s_ref = false}
cc_s_ref := struct{R:?cc_s_class = false}
cc_s_alias := cc_s_in
cc_s_via := struct{W:cc_s_alias}
cc_s_fn := struct{H:type{_(:cc_s_fn):cc_s_fn}}
