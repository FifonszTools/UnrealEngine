# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Classes that are the bodies of functions with no parameters and name each other, in value domains and in signatures.

prr_pair() := class{PrrPairY:?prr_pair_b() = false}
prr_pair_b() := class{PrrPairZ:?prr_pair() = false}

prr_made() := class{PrrMadeY:prr_made_b() = prr_made_b(){}}
prr_made_b() := class{PrrMadeZ:prr_made() = prr_made(){}}

prr_three() := class{PrrThreeY:?prr_three_b() = false}
prr_three_b() := class{PrrThreeZ:?prr_three_c() = false}
prr_three_c() := class{PrrThreeW:?prr_three() = false}

prr_sig() := class{PrrSigM(X:prr_sig_b()):void = {}}
prr_sig_b() := class{PrrSigZ:?prr_sig() = false}

prr_later_b() := class{PrrLaterZ:?prr_later() = false}
prr_later() := class{PrrLaterM(X:prr_later_b()):void = {}}

prr_both() := class{PrrBothM(X:prr_both_b()):void = {}}
prr_both_b() := class{PrrBothN(Y:prr_both()):void = {}}

prr_ret() := class{PrrRetM():prr_ret_b() = prr_ret_b(){}}
prr_ret_b() := class{PrrRetN():prr_ret() = prr_ret(){}}

prr_mixed() := class{PrrMixedM(X:?prr_mixed_b()):[]prr_mixed() = array{}}
prr_mixed_b() := class{PrrMixedN:?prr_mixed_c() = false}
prr_mixed_c() := interface{PrrMixedP(Q:prr_mixed()):void}

prr_arg_p(t:castable_subtype(any)) := class{}
prr_arg() := class{PrrArgX:?prr_arg_p(prr_arg_b()) = false}
prr_arg_b() := class{PrrArgY:?prr_arg_p(prr_arg()) = false}

prr_unique_p(t:subtype(comparable)) := class{}
prr_unique() := class<unique>{PrrUniqueX:?prr_unique_p(prr_unique()) = false}

prr_concrete_p(t:concrete_subtype(any)) := class{}
prr_concrete() := class<concrete>{PrrConcreteM():void = {X:?prr_concrete_p(prr_concrete()) = false}}
PrrConcreteX:?prr_concrete_p(prr_concrete()) = false
