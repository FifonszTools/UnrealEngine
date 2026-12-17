# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Parametric classes that give themselves to a super type as its argument, that name module data written after them, and
# that are called in a method with a `where`.

pcr_comparer(t:type) := interface:
    Less(Other:t):logic

pcr_number(t:type) := class(pcr_comparer(pcr_number(t))):
    Value:?t = false
    Less<override>(Other:pcr_number(t)):logic = false

pcr_base(t:type) := class:
    Get():?t = false

pcr_getter(t:type) := class(pcr_base(pcr_getter(t))):
    Held:?t = false

pcr_list_base(t:type) := class:
    All():[]t = array{}

pcr_lister(t:type) := class(pcr_list_base([]pcr_lister(t))):
    Held:?t = false

pcr_source(t:type) := interface{Get():?t}

pcr_chain(t:type) := interface(pcr_source(pcr_chain(t))){}

pcr_chain_impl := class(pcr_chain(int)){Get<override>():?pcr_chain(int) = false}

PcrGet(X:pcr_getter(int)):?pcr_getter(int) = X.Get()

PcrUp(X:pcr_getter(int)):pcr_base(pcr_getter(int)) = X

PcrAll(X:pcr_lister(int)):[][]pcr_lister(int) = X.All()

PcrLess(X:pcr_number(int), Y:pcr_number(int)):logic = X.Less(Y)

PcrCompare(X:pcr_number(int)):pcr_comparer(pcr_number(int)) = X

pcr_other(t:type) := class{}

pcr_later(t:type) := class:
    Named:?PcrLaterType = false
    Other:?PcrOtherType = false
    Listed:[]PcrSelfType = array{}
    Take(X:?PcrLaterType):?PcrOtherType = false

PcrLaterType:type = int

PcrOtherType:type = pcr_other(int)

PcrSelfType:type = pcr_later(int)

pcr_later_interface(t:type) := interface{Take(X:?PcrLaterFloat):void}

PcrLaterFloat:type = float

pcr_where(t:type) := class:
    Same(X:pcr_where(t), Y:u where u:type):u = Y
    Bound(X:u where u:subtype(pcr_where(t))):u = X
