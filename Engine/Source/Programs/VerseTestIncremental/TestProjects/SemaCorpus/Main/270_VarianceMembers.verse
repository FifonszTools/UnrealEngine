# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The variance members of the class of a parametric type in the digest: the type variables of the function in the types of the members of the class, by polarity, and of its `var` members. `semacompare Main` lists the lines of the digest as the same but for the classes at the end, whose members are not handled.

vm_closed<public> := class:
    Value<public>:int = 0

vm_holder<public>(t:type) := class:
    Held<public>:?t = false

# Positive uses: data of the type variable, in an option, an array, a map and a tuple
vm_positive<public>(t:type) := class:
    One<public>:?t = false
    Many<public>:[]t = array{}
    ByKey<public>:[int]t = map{}
    Pair<public>:tuple(?t, int) = (false, 0)

# Negative uses: the parameters of methods
vm_negative<public>(t:type) := class:
    Take<public>(X:t):void = {}
    TakeMany<public>(Xs:[]t, N:int):void = {}

# Both, of two type variables: a method, and data that is a function
vm_both<public>(t:type, u:type) := class:
    Convert<public>(X:t, Default:u):u = Default
    Fn<public>:type{_(:u):?t}
    Back<public>:?u = false

# `var` members: the type variables of their types are apart from the others
vm_var<public>(t:type) := class:
    var Current<public>:?t = false
    var Count<public>:int = 0
    Fixed<public>:?t = false

vm_only_var<public>(t:type) := class:
    var Current<public>:?t = false

# No use of the type variable: no variance member
vm_unused<public>(t:type) := class:
    Value<public>:int = 0

vm_empty<public>(t:type) := class {}

# The class itself, as it is written
vm_self<public>(t:type) := class:
    Item<public>:?t = false
    Next<public>:?vm_self(t) = false
    Same<public>(Other:vm_self(t)):void = {}

# A class and an instance with no type variable in them
vm_with_closed<public>(t:type) := class:
    Closed<public>:?vm_closed = false
    Instance<public>:?vm_holder(int) = false
    Item<public>:?t = false

# A super class and a super interface with no type variable in them
vm_closed_interface<public> := interface:
    Count<public>():int

vm_derived<public>(t:type) := class(vm_closed, vm_closed_interface):
    Item<public>:?t = false
    Count<override>():int = 0

# An interface
vm_interface<public>(t:type) := interface:
    Get<public>()<transacts><decides>:t
    Put<public>(X:t):void

# A method with a type variable of its own, and a type variable with a bound
vm_method<public>(t:type) := class:
    Pick<public>(X:t, Y:u where u:type):u = Y

vm_bounded<public>(t:subtype(vm_closed)) := class:
    Item<public>:?t = false
    Read<public>(X:t):int = X.Value

# A type variable in a subtype and a generator
vm_formers<public>(t:type) := class:
    Kind<public>:subtype(t)
    Each<public>(Items:generator(t)):void = {}

# An instance with a type variable in its arguments, as a member, as a super type, and with a type variable of a method
vm_of_instance<public>(t:type) := class:
    Wrapped<public>:?vm_holder(t) = false

vm_of_super<public>(t:type) := class(vm_holder(t)):
    Extra<public>:?t = false

vm_of_method_instance<public>(t:type) := class:
    Use<public>(X:vm_holder(u) where u:subtype(t)):void = {}

# A super type that is a call of a name that means several functions is of the function the count of its arguments leaves:
# the others are no super type of the class, and no ring of super types goes through them
obr1_f<public>() := interface{}
obr1_f<public>(t:type) := interface(obr1_g()){}
obr1_g<public>() := interface(obr1_f()){}
obr1_c<public> := class(obr1_f(int)){}

obr2_f<public>() := interface{}
obr2_f<public>(t:type) := class(obr2_g()){}
obr2_g<public>() := interface(obr2_f()){}
obr2_X<public>:?obr2_f(int) = false

obr3_f<public>() := interface{ Get<public>():int }
obr3_f<public>(t:type) := interface(obr3_g()){ Put<public>(X:t):void }
obr3_g<public>() := interface(obr3_f()){ More<public>():int }
obr3_c<public> := class(obr3_f(int)){ Get<override>():int = 1; Put<override>(X:int):void = {}; More<override>():int = 2 }
obr3_H<public>(A:obr3_f(int)):obr3_g() = A
obr3_K<public>(A:obr3_c):obr3_f() = A

obr4_f<public>() := interface{}
obr4_f<public>(t:type) := interface(obr4_g()){}
obr4_g<public>() := interface(obr4_h()){}
obr4_h<public>() := interface(obr4_f()){}
obr4_c<public> := class(obr4_f(int)){}

obr5_m<public> := module{ obr5_f<public>(t:type) := interface(obr5_g()){} }
using{obr5_m}
obr5_f<public>() := interface{}
obr5_g<public>() := interface(obr5_f()){}
obr5_c<public> := class(obr5_f(int)){}

obr6_f<public>(t:type) := interface{}
obr6_f<public>(t:type, u:type) := interface(obr6_g()){}
obr6_g<public>() := interface(obr6_f(int)){}
obr6_c<public> := class(obr6_f(int, int)){}

# The name with a context and with a qualifier
obr7_m<public> := module{ f<public>() := interface{}
    f<public>(t:type) := interface(obr7_g()){} }
obr7_g<public>() := interface(obr7_m.f()){}
obr7_c<public> := class(obr7_m.f(int)){}

obr8_m<public> := module{ obr8_f<public>() := interface{}
    obr8_f<public>(t:type) := interface(obr8_g()){} }
using{obr8_m}
obr8_g<public>() := interface((obr8_m:)obr8_f()){}
obr8_c<public> := class((obr8_m:)obr8_f(int)){}

# A function with itself of another count as super type
obr9_f<public>() := interface{}
obr9_f<public>(t:type) := interface(obr9_f()){}
obr9_c<public> := class(obr9_f(int)){}

# The members a class inherits from an instance: the inherited version of the variance members
vi_base<public>(u:type) := class:
    Got<public>:?u = false
    Put<public>(X:u):void = {}
    Both<public>(X:u):u = X
    Twice<public>:tuple(?u, []u) = (false, array{})
    var Kept<public>:?u = false

vi_pair<public>(u:type, v:type) := class:
    First<public>:?u = false
    Second<public>(X:v):void = {}

vi_face<public>(u:type) := interface:
    Read<public>():?u

vi_plain<public>(t:type) := class(vi_base(t)){}

vi_own<public>(t:type) := class(vi_base(t)):
    Own<public>:?t = false

vi_swapped<public>(t:type, u:type) := class(vi_pair(u, t)){}

vi_same<public>(t:type) := class(vi_pair(t, t)){}

vi_closed_arg<public>(t:type) := class(vi_pair(t, int)){}

vi_closed_first<public>(t:type) := class(vi_pair(int, t)){}

vi_two<public>(t:type) := class(vi_base(t), vi_face(t)):
    Read<override>():?t = false

vi_face_only<public>(t:type) := interface(vi_face(t)){}

vi_bounded<public>(t:subtype(comparable)) := class(vi_base(t)){}

vi_closed_and_instance<public>(t:type) := class(vm_closed, vi_face(t)):
    Read<override>():?t = false

vi_override<public>(t:type) := class(vi_base(t)):
    Got<override>:?t = false

# An argument of the instance that is made of a type variable
vi_array<public>(t:type) := class(vi_base([]t)){}

vi_tuple<public>(t:type, u:type) := class(vi_base(tuple(t, u, t))){}

vi_map<public>(t:type) := class(vi_pair([int]t, ?t)){}

vi_function<public>(t:type) := class(vi_base(type{_(:t):t})){}

vi_mixed<public>(t:type) := class(vi_pair(t, []t)){}

vi_face_array<public>(t:type) := interface(vi_face([]t)){}

# An instance of a parametric class written in a member of the class: its members are walked, with the argument where
# they have the type variable, each time the instance is written
vc_holder<public>(u:type) := class:
    Item<public>:?u = false
    Take<public>(X:u):void = {}

vc_pair<public>(u:type, v:type) := class:
    First<public>:?u = false
    Second<public>(X:v):void = {}

vc_face<public>(u:type) := interface:
    Read<public>():?u

vc_plain<public>(t:type) := class:
    VcInner<public>:?vc_holder(t) = false

vc_twice<public>(t:type) := class:
    A<public>:?vc_holder(t) = false
    B<public>:?vc_holder(t) = false

vc_param<public>(t:type) := class:
    Put<public>(X:vc_holder(t)):void = {}

vc_both<public>(t:type) := class:
    Map<public>(X:vc_holder(t)):vc_holder(t) = X

vc_array<public>(t:type) := class:
    Items<public>:[]vc_holder(t) = array{}

vc_arg_array<public>(t:type) := class:
    VcInner<public>:?vc_holder([]t) = false

vc_two<public>(t:type, u:type) := class:
    Swapped<public>:?vc_pair(u, t) = false

vc_closed_arg<public>(t:type) := class:
    Half<public>:?vc_pair(int, t) = false

vc_same<public>(t:type) := class:
    Same<public>:?vc_pair(t, t) = false

vc_tuple<public>(t:type) := class:
    Both<public>:tuple(?vc_holder(t), ?t) = (false, false)

vc_of_face<public>(t:type) := class:
    Face<public>:?vc_face(t) = false

vc_and_own<public>(t:type) := class:
    Own<public>:?t = false
    VcInner<public>:?vc_holder(t) = false
    Last<public>(X:t):t = X

vc_in_face<public>(t:type) := interface:
    Make<public>():?vc_holder(t)

# The instance and its negative class under the two value types of a `var`, and an instance in an argument
vc_var<public>(t:type) := class:
    var Kept<public>:?vc_holder(t) = false

vc_nested<public>(t:type) := class:
    Deep<public>:?vc_holder(vc_holder(t)) = false

# One instance of a parametric interface named twice in the list of a class: each written instance is listed
sti_face<public>(t:type) := interface{}
sti_alias<public> := sti_face(int)
sti_alias_two<public> := sti_face(int)
sti_of(t:type) := sti_face(t)
sti_of_alias<public> := sti_of(int)

sti_written_twice<public> := class(sti_face(int), sti_face(int)){}
sti_written_and_alias<public> := class(sti_face(int), sti_alias){}
sti_two_aliases<public> := class(sti_alias, sti_alias_two){}
sti_function_twice<public> := class(sti_of(int), sti_of(int)){}
sti_parametric<public>(t:type) := class(sti_face(t), sti_face(t)){}
sti_three<public> := class(sti_face(int), sti_face(int), sti_face(int)){}
sti_interface<public> := interface(sti_face(int), sti_alias, sti_face(int)){}
sti_function_alias<public> := class(sti_of_alias, sti_of(int), sti_face(int)){}

# One instance named twice, no member
rti_t2 := module:
    rti_c := class(rti_i(int), rti_i(int)){}
    rti_i(t:type) := interface{}

# One instance of an interface inherited twice, once through an alias
rti_i5 := module:
    rti_c := class(rti_i(int), rti_al){}
    rti_al := rti_i(int)
    rti_i(t:type) := interface{}

# Other order
rti_i5o := module:
    rti_i(t:type) := interface{}
    rti_al := rti_i(int)
    rti_c := class(rti_i(int), rti_al){}

# An instance that is written in the class of another instance, in a member: it has the flow types of that instance
vd_inner<public>(v:type) := class:
    Item<public>:?v = false
    Take<public>(X:v):void = {}

vd_outer<public>(u:type) := class:
    In<public>:?vd_inner(u) = false
    Fn<public>(X:vd_inner(u)):void = {}
    VdPlain<public>:?u = false

vd_outer_two<public>(a:type, b:type) := class:
    Swapped<public>:?vc_pair(b, a) = false
    Half<public>:?vc_pair(int, a) = false

vd_outer_deep<public>(u:type) := class:
    Deep<public>:?vd_outer(u) = false

vd_outer_made<public>(u:type) := class:
    Made<public>:?vd_inner([]u) = false

vd_site<public>(t:type) := class:
    Site<public>:?vd_outer(t) = false

vd_site_param<public>(t:type) := class:
    Give<public>(X:vd_outer(t)):void = {}

vd_site_two<public>(t:type, u:type) := class:
    Site<public>:?vd_outer_two(u, t) = false

vd_site_deep<public>(t:type) := class:
    Site<public>(X:vd_outer_deep(t)):?vd_outer_deep(t) = false

vd_super<public>(t:type) := class(vd_outer(t)){}

vd_super_two<public>(t:type, u:type) := class(vd_outer_two(t, u)){}

vd_super_deep<public>(t:type) := class(vd_outer_deep([]t)){}

# Not handled: an argument of the inner instance that is made of the type variable
vd_site_made<public>(t:type) := class:
    Site<public>:?vd_outer_made(t) = false

# What a class inherits through the super types of an instance: each definition once, with what it overrides
ve_top<public>(u:type) := interface:
    Get<public>():?u = false
    Put<public>(X:u):void = {}

ve_mid<public>(u:type) := interface(ve_top(u)):
    Mid<public>():[]u = array{}

ve_mid_two<public>(a:type, b:type) := interface(ve_top(b)):
    Other<public>():?a = false

ve_mid_closed<public>(u:type) := interface(ve_top(int)):
    Open<public>(X:u):void = {}

ve_base<public>(u:type) := class(ve_top(u)):
    Get<override>():?u = false
    Own<public>:?u = false
    var Kept<public>:?u = false

ve_base_of_mid<public>(u:type) := class(ve_base(u), ve_mid(u)):
    Mid<override>():[]u = array{}

ve_leaf<public>(t:type) := class(ve_mid(t)){}

ve_leaf_two<public>(t:type, u:type) := class(ve_mid_two(u, t)){}

ve_leaf_closed<public>(t:type) := class(ve_mid_closed(t)){}

ve_leaf_base<public>(t:type) := class(ve_base(t)){}

ve_leaf_both<public>(t:type) := class(ve_base(t), ve_mid(t)){}

ve_leaf_faces<public>(t:type) := class(ve_mid(t), ve_top(t)){}

ve_leaf_three<public>(t:type) := class(ve_base_of_mid(t)){}

ve_leaf_own<public>(t:type) := class(ve_mid(t)):
    Get<override>():?t = false
    Mine<public>:?t = false

ve_leaf_made<public>(t:type) := class(ve_mid([]t)){}

ve_leaf_face<public>(t:type) := interface(ve_mid(t), ve_mid_closed(t)){}

ve_closed<public> := class(ve_top(int)){}

ve_leaf_after_closed<public>(t:type) := class(ve_closed, ve_mid_closed(t)){}

# The class of an instance as it is written in its own members: the instance itself
vf_node<public>(u:type) := class:
    VfValue<public>:?u = false
    VfNext<public>:?vf_node(u) = false

vf_node_join<public>(u:type) := class:
    VfItem<public>:?u = false
    VfJoin<public>(Other:vf_node_join(u)):void = {}

vf_list<public>(t:type) := class:
    VfHead<public>:?vf_node(t) = false

vf_list_join<public>(t:type) := class:
    VfFirst<public>:?vf_node_join(t) = false

vf_list_param<public>(t:type) := class:
    VfAdd<public>(X:vf_node_join(t)):void = {}

vf_list_super<public>(t:type) := class(vf_node(t)){}

vf_list_super_join<public>(t:type) := class(vf_node_join(t)){}

# An instance in a `var`: its two value types are of one written instance
vf_var<public>(t:type) := class:
    var VfKept<public>:?vc_holder(t) = false

vf_var_two<public>(t:type) := class:
    var VfBoth<public>:tuple(?vc_holder(t), ?vc_holder(t)) = (false, false)

vf_var_face<public>(t:type) := class:
    var VfFace<public>:?vc_face(t) = false
    VfAfter<public>:?vc_holder(t) = false

# An instance in an argument of an instance
vf_nested<public>(t:type) := class:
    VfDeep<public>:?vc_holder(vc_holder(t)) = false

vf_nested_param<public>(t:type) := class:
    VfGive<public>(X:vc_holder(vc_holder(t))):void = {}

vf_nested_pair<public>(t:type) := class:
    VfPair<public>:?vc_pair(vc_holder(t), vc_holder(t)) = false

vf_nested_three<public>(t:type) := class:
    VfThree<public>:?vc_holder(vc_holder(vc_holder(t))) = false

vf_nested_super<public>(t:type) := class(vc_holder(vc_holder(t))){}

vf_nested_var<public>(t:type) := class:
    var VfDeepKept<public>:?vc_holder(vc_holder(t)) = false

# The class as it is written, with an instance in a member: the instance is come to again
vf_self<public>(t:type) := class:
    VfSite<public>:?vc_holder(t) = false
    VfMap<public>(X:vf_self(t)):vf_self(t) = X

vf_self_var<public>(t:type) := class:
    VfOne<public>:?vc_holder(t) = false
    var VfMore<public>:?vf_self_var(t) = false

vf_self_arg<public>(t:type) := class:
    VfIn<public>:?vc_holder(vf_self_arg(t)) = false
    VfOwn<public>(X:t):void = {}

# An instance of a parametric struct
vg_struct<public>(u:type) := struct:
    VgS<public>:?u = false

vg_struct_two<public>(a:type, b:type) := struct:
    VgA<public>:?a = false
    VgB<public>:[]b = array{}

vg_struct_of<public>(u:type) := struct:
    VgHeld<public>:?vc_holder(u) = false

vg_member<public>(t:type) := class:
    VgItems<public>:[]vg_struct(t) = array{}

vg_param<public>(t:type) := class:
    VgTake<public>(X:vg_struct(t)):void = {}

vg_two<public>(t:type, u:type) := class:
    VgPair<public>:?vg_struct_two(u, t) = false

vg_var<public>(t:type) := class:
    var VgKept<public>:?vg_struct(t) = false

vg_inner<public>(t:type) := class:
    VgOuter<public>:?vg_struct_of(t) = false

vg_in_class<public>(u:type) := class:
    VgOf<public>:?vg_struct(u) = false

vg_super<public>(t:type) := class(vg_in_class(t)){}

# An instance whose argument is a type variable of a method: the walk goes on to the bounds of the variable
vh_plain<public>(t:type) := class:
    VhUse<public>(X:vc_holder(u) where u:subtype(t)):void = {}

vh_free<public>(t:type) := class:
    VhAny<public>(X:vc_holder(u) where u:type):?t = false

vh_result<public>(t:type) := class:
    VhMake<public>(X:u where u:subtype(t)):?vc_holder(u) = false

vh_two<public>(t:type, w:type) := class:
    VhBoth<public>(X:vc_pair(u, v), Y:v where u:subtype(t), v:subtype(w)):void = {}

vh_mixed<public>(t:type) := class:
    VhMixed<public>(X:vc_pair(u, t) where u:subtype(t)):void = {}

vh_twice<public>(t:type) := class:
    VhTwice<public>(X:vc_holder(u), Y:vc_holder(u) where u:subtype(t)):void = {}

vh_made<public>(t:type) := class:
    VhMade<public>(X:vc_holder([]u) where u:subtype(t)):void = {}

vh_face<public>(t:type) := interface:
    VhRead<public>(X:vc_face(u) where u:subtype(t)):void

vh_inner<public>(t:type) := class:
    VhIn<public>(X:vd_outer(u) where u:subtype(t)):void = {}

vh_nested<public>(t:type) := class:
    VhDeep<public>(X:vc_holder(vc_holder(u)) where u:subtype(t)):void = {}

vh_beside<public>(t:type) := class:
    VhOwn<public>:?vc_holder(t) = false
    VhOther<public>(X:vc_holder(u), Y:t where u:subtype(t)):t = Y

# An instance of a class that has a method with type variables of its own: the instance has them anew, with their bounds
vj_base<public>(u:type) := class:
    VjHeld<public>:?u = false
    VjPick<public>(X:v, Y:u where v:type):v = X
    VjBound<public>(X:v where v:subtype(u)):?v = false

vj_face<public>(u:type) := interface:
    VjConvert<public>(X:v where v:subtype(u)):?u

vj_super<public>(t:type) := class(vj_base(t)){}

vj_super_made<public>(t:type) := class(vj_base([]t)){}

vj_face_leaf<public>(t:type) := interface(vj_face(t)){}

vj_member<public>(t:type) := class:
    VjSite<public>:?vj_base(t) = false

vj_param<public>(t:type) := class:
    VjGive<public>(X:vj_base(t)):void = {}

vj_two_sites<public>(t:type, w:type) := class:
    VjBoth<public>:tuple(?vj_base(t), ?vj_base(w)) = (false, false)

vj_inner<public>(u:type) := class:
    VjIn<public>:?vj_base(u) = false
    VjInFace<public>:?vj_face(u) = false

vj_outer<public>(t:type) := class:
    VjOut<public>:?vj_inner(t) = false

vj_var<public>(t:type) := class:
    var VjKept<public>:?vj_base(t) = false

# A data member whose type is a call of a function that returns a type: the call has two flow types for each type
# variable of the function, as an instance has
vk_arr<public>(t:type) := []t
vk_opt<public>(t:type) := ?t
vk_id<public>(t:type) := t
vk_pair<public>(t:type, u:type) := tuple(t, u)
vk_map<public>(t:type) := [int]t
vk_keep<public>(t:type) := int

vk_plain<public>(t:type) := class:
    VkItems<public>:vk_arr(t) = array{}

vk_ident<public>(t:type) := class:
    VkValue<public>:vk_id(t)

vk_two<public>(t:type) := class:
    VkFirst<public>:vk_arr(t) = array{}
    VkSecond<public>:vk_arr(t) = array{}
    VkThird<public>:[]t = array{}

vk_pairs<public>(t:type, u:type) := class:
    VkBoth<public>:vk_pair(t, u)
    VkSame<public>:vk_pair(t, t)
    VkSwapped<public>:vk_pair(u, t)
    VkHalf<public>:vk_pair(int, u)

vk_self<public>(t:type) := class:
    VkSelfItems<public>:vk_arr(t) = array{}
    VkSelfNext<public>:?vk_self(t) = false
    VkSelfPush<public>(X:t):vk_self(t) = vk_self(t){}
    VkSelfTop<public>()<decides><transacts>:t = VkSelfItems[0]

vk_made<public>(t:type) := class:
    VkMadeItems<public>:vk_arr([]t) = array{}
    VkMadeTuple<public>:vk_opt(tuple(t, int)) = false
    VkMadeMap<public>:vk_map(?t) = map{}

vk_unused<public>(t:type) := class:
    VkUnused<public>:vk_keep(t) = 0

vk_box<public>(t:type) := class:
    VkBoxValue<public>:t

vk_inst<public>(t:type) := class:
    VkInstItems<public>:vk_arr(vk_box(t)) = array{}
    VkInstOne<public>:vk_id(vk_box(t))

vk_method<public>(t:type) := class:
    VkMethodItems<public>:vk_opt(t) = false
    VkMethodGet<public>():?t = VkMethodItems
    VkMethodSet<public>(X:t):void = {}

vk_face<public>(t:type) := interface:
    VkFaceSize<public>():int

vk_under<public>(t:type) := class(vk_face(t)):
    VkUnderItems<public>:vk_arr(t) = array{}
    VkFaceSize<override>():int = VkUnderItems.Length

vk_struct<public>(t:type) := struct:
    VkStructItems<public>:vk_arr(t) = array{}
    VkStructOne<public>:vk_id(t)

# A parameter and a return type of a method that are a call of a function that returns a type
vl_param<public>(t:type) := class:
    VlTake<public>(X:vk_arr(t)):void = {}

vl_result<public>(t:type) := class:
    VlGive<public>():vk_opt(t) = false

vl_both<public>(t:type) := class:
    VlBoth<public>(X:vk_id(t)):vk_id(t) = X

vl_two<public>(t:type) := class:
    VlTwo<public>(X:vk_arr(t), Y:vk_opt(t)):void = {}
    VlMixed<public>(X:vk_arr(t), Y:t, Z:int):t = Y

vl_with_data<public>(t:type) := class:
    VlKept<public>:vk_arr(t) = array{}
    VlRead<public>():vk_arr(t) = VlKept
    VlWrite<public>(X:vk_arr(t)):vl_with_data(t) = vl_with_data(t){VlKept := X}

vl_method_var<public>(t:type) := class:
    VlOwn<public>(X:vk_id(u) where u:type):u = X
    VlBound<public>(X:vk_arr(u) where u:subtype(t)):void = {}
    VlOuter<public>(X:vk_id(t)):t = X

vl_pairs<public>(t:type, u:type) := class:
    VlPair<public>(X:vk_pair(t, u)):vk_pair(u, t) = (X(1), X(0))

vl_face<public>(t:type) := interface:
    VlFaceTake<public>(X:vk_arr(t)):void
    VlFaceGive<public>():vk_opt(t)

vl_inst<public>(t:type) := class:
    VlInst<public>(X:vk_arr(vk_box(t))):vk_opt(vk_box(t)) = false
