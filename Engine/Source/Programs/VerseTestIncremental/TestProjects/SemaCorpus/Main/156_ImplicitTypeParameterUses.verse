# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Type variables of a `where` that are arguments of parametric types with a bound before their own type is written.

itu_base := class {}

itu_derived := class(itu_base) {}

itu_shape := interface {}

itu_circle := class(itu_shape) {}

itu_castable := class<castable> {}

itu_of_base(t:subtype(itu_base)) := class:
    Data:t

itu_of_derived(t:subtype(itu_derived)) := class:
    Data:t

itu_of_shape(t:subtype(itu_shape)) := class:
    Data:t

itu_of_castable(t:castable_subtype(itu_castable)) := class:
    Data:t

itu_pair(t:type, u:subtype(comparable)) := class:
    First:t
    Second:u

itu_any(t:type) := class:
    Data:t

ItuSame(:itu_of_base(t) where t:subtype(itu_base)):void = {}
ItuNarrower(:itu_of_base(t) where t:subtype(itu_derived)):void = {}
ItuTwo(X:itu_of_base(t), Y:itu_of_derived(t) where t:subtype(itu_derived)):void = {}
ItuFunction(G(:itu_of_base(t)):void, X:t where t:subtype(itu_base)):void = {}
ItuReturn(X:t where t:subtype(itu_derived)):?itu_of_base(t) = false
ItuTuple(X:tuple(itu_of_base(t), ?itu_of_derived(t)) where t:subtype(itu_derived)):void = {}
ItuInterface(:itu_of_shape(t) where t:subtype(itu_circle)):void = {}
ItuFormers(X:[]itu_of_shape(t), Y:?itu_of_shape(t) where t:subtype(itu_shape)):void = {}
ItuCastable(:itu_of_castable(t) where t:castable_subtype(itu_castable)):void = {}
ItuPair(X:itu_pair(t, int), Y:itu_pair(u, int) where t:type, u:subtype(comparable)):void = {}
ItuAny(X:itu_any(t), Y:itu_any([]t) where t:subtype(comparable)):void = {}

itu_user(t:subtype(itu_base)) := class:
    Check(X:itu_of_base(t), Y:itu_of_base(u) where u:subtype(t)):void = {}
