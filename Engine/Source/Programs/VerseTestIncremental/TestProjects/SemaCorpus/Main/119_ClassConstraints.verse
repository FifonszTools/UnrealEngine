# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What a class is castable and concrete by, where a type with constraints is expected: a class and an instance of a parametric class as a value of `castable_subtype(..)`, `concrete_subtype(..)` and `castable_concrete_subtype(..)`; a value of a class, of a class with no specifier and of an instance as the argument of a type variable whose bound has constraints, inferred and explicit; and the join of two classes as that argument, which satisfies what both classes do where the join is their super class, their interface or `any`, in an `if`, an array, a tuple and a local. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

kc_base := class<castable>{}
kc_derived := class(kc_base){}
kc_other := class(kc_base){}
kc_plain := class{}
kc_plain_other := class{}
kc_concrete := class<concrete>{X:int = 0}
kc_concrete_child := class(kc_concrete){Y:int = 1}
kc_defaults := class{X:int = 0}
kc_needs := class{X:int}
kc_interface := interface<castable>{}
kc_impl_a := class(kc_interface){}
kc_impl_b := class(kc_interface){}

# A class, and an instance of a parametric class, where a type with constraints is expected
KcValueCastable:castable_subtype(kc_base) = kc_derived
KcValueConcrete:concrete_subtype(kc_concrete) = kc_concrete_child
KcValueConcreteParam:concrete_subtype(any) = fn_concrete_box(int)
KcValueConcreteParamBase:concrete_subtype(fn_castable) = fn_derived_box(int)
KcValueSubtypeParam:subtype(fn_castable) = fn_derived_box(int)
KcValueCastableConcrete:castable_concrete_subtype(kc_base) = kc_other

KcCastableAny(X:t where t:castable_subtype(any)):t = X
KcCastableBase(X:t where t:castable_subtype(kc_base)):t = X
KcCastableInterface(X:t where t:castable_subtype(kc_interface)):t = X
KcConcreteAny(X:t where t:concrete_subtype(any)):t = X
KcConcreteBase(X:t where t:concrete_subtype(kc_concrete)):t = X
KcCastableConcreteAny(X:t where t:castable_concrete_subtype(any)):t = X
KcSubtypeAny(X:t where t:subtype(any)):t = X
KcExplicit(t:castable_subtype(kc_base), X:t):t = X
KcExplicitConcrete(t:concrete_subtype(any), X:t):t = X

# A value of a class is the argument of a type variable whose bound has constraints
KcCallCastableAny():kc_derived = KcCastableAny(kc_derived{})
KcCallCastableBase():kc_derived = KcCastableBase(kc_derived{})
KcCallCastableItself():kc_base = KcCastableBase(kc_base{})
KcCallCastableInterface():kc_impl_a = KcCastableInterface(kc_impl_a{})
KcCallConcreteAny():kc_concrete = KcConcreteAny(kc_concrete{})
KcCallConcreteDefaults():kc_defaults = KcConcreteAny(kc_defaults{})
KcCallConcreteChild():kc_concrete_child = KcConcreteBase(kc_concrete_child{})
KcCallConcreteParam():fn_concrete_box(int) = KcConcreteAny(fn_concrete_box(int){})
KcCallCastableConcrete():kc_derived = KcCastableConcreteAny(kc_derived{})
KcCallSubtypePlain():kc_plain = KcSubtypeAny(kc_plain{})
KcCallSubtypeNeeds():kc_needs = KcSubtypeAny(kc_needs{X := 1})
KcCallSubtypeParam():fn_derived_box(int) = KcSubtypeAny(fn_derived_box(int){})
KcCallExplicit():kc_derived = KcExplicit(kc_derived, kc_derived{})
KcCallExplicitConcrete():kc_defaults = KcExplicitConcrete(kc_defaults, kc_defaults{})
KcCallExplicitConcreteParam():fn_concrete_box(int) = KcExplicitConcrete(fn_concrete_box(int), fn_concrete_box(int){})

# The join of two classes is the argument: it satisfies what both classes do, whatever the join is
KcJoinSuper(P:logic):kc_base = KcCastableBase(if (P?) then kc_derived{} else kc_other{})
KcJoinSuperAny(P:logic):kc_base = KcCastableAny(if (P?) then kc_derived{} else kc_other{})
KcJoinSame(P:logic):kc_derived = KcCastableAny(if (P?) then kc_derived{} else kc_derived{})
KcJoinSubclass(P:logic):kc_base = KcCastableAny(if (P?) then kc_derived{} else kc_base{})
KcJoinUnrelated(P:logic):void = KcCastableAny(if (P?) then kc_derived{} else kc_impl_a{})
KcJoinInterface(P:logic):kc_interface = KcCastableInterface(if (P?) then kc_impl_a{} else kc_impl_b{})
KcJoinInterfaceAny(P:logic):kc_interface = KcCastableAny(if (P?) then kc_impl_a{} else kc_impl_b{})
KcJoinConcrete(P:logic):kc_concrete = KcConcreteAny(if (P?) then kc_concrete{} else kc_concrete_child{})
KcJoinConcreteUnrelated(P:logic):void = KcConcreteAny(if (P?) then kc_concrete{} else kc_defaults{})
KcJoinPlain(P:logic):void = KcSubtypeAny(if (P?) then kc_plain{} else kc_plain_other{})
KcJoinThree(P:logic, Q:logic):kc_base = KcCastableAny(if (P?) then kc_derived{} else if (Q?) then kc_other{} else kc_base{})
KcJoinArray():[]kc_base = array{kc_derived{}, kc_other{}}
KcJoinArrayCall():[]kc_base = array{KcCastableAny(kc_derived{}), KcCastableAny(kc_other{})}
KcJoinTuple(P:logic):tuple(kc_base, int) = (KcCastableBase(if (P?) then kc_derived{} else kc_other{}), 1)
KcJoinLocal(P:logic):kc_base =
    X := if (P?) then kc_derived{} else kc_other{}
    KcCastableBase(X)

# An instance of a parametric type whose parameter is bounded above, or requires a castable or concrete type, in a declaration
kc_bounded(t:castable_concrete_subtype(kc_base)) := class{}
KcBoundedData:?kc_bounded(kc_derived) = false
KcBoundedComparable:?fn_cbox(int) = false
KcBoundedSubtype:?mt_bounded(mt_other) = false
kc_bounded_alias := kc_bounded(kc_other)
kc_bounded_arg := kc_other
kc_bounded_arg_alias := kc_bounded_arg
KcBoundedAliasData:?kc_bounded(kc_bounded_arg) = false
KcBoundedAliasParam(X:kc_bounded(kc_bounded_arg_alias)):void = {}
KcBoundedAliasResult():?kc_bounded(kc_bounded_arg_alias) = false
KcBoundedBuiltIn:?fn_cbox(string) = false
kc_concrete_of(t:concrete_subtype(any)) := class{}
KcBoundedInstance:?kc_concrete_of(fn_derived_box(int)) = false
KcBoundedInstanceMarked:[]kc_concrete_of(fn_concrete_box(float)) = array{}
KcBoundedInstanceNested():?kc_concrete_of(kc_concrete_of(fn_derived_box(int))) = false
kc_bounded_holder := class:
    Late:?kc_bounded(kc_bounded_late) = false
kc_bounded_late := class(kc_base){}
KcBoundedParam(X:kc_bounded(kc_derived)):void = {}
KcBoundedResult():?kc_bounded(kc_other) = false
KcBoundedExplicit(t:castable_concrete_subtype(kc_base), X:?kc_bounded(t)):void = {}
KcBoundedWhere(X:t where t:subtype(mt_other)):?mt_bounded(t) = false
KcBoundedLocal():void =
    X:?kc_bounded(kc_derived) = false
