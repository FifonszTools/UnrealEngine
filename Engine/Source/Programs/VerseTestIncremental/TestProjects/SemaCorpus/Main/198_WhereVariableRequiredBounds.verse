# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A type variable of a `where` given to a parametric type before its own type is read: what the parameter requires flows into its bound.

wrb_comparable(t:subtype(comparable)) := class{}
wrb_any(t:type) := class{}
wrb_base := class{}
wrb_castable(t:castable_subtype(wrb_base)) := class{}
wrb_unique := class<unique>{}
wrb_enum := enum{WrbA, WrbB}

WrbSame(Z:wrb_comparable(t), Y:[t]int where t:subtype(comparable)):int = 0
WrbLater(Y:[]t, Z:wrb_comparable(t) where t:subtype(comparable)):int = 0
WrbTwice(Z:wrb_comparable(t), W:wrb_comparable(t), Y:[]t where t:subtype(comparable)):int = 0
WrbNarrower(Z:wrb_comparable(t), Y:[]t where t:subtype(int)):int = 0
WrbClass(Z:wrb_comparable(t), Y:[]t where t:subtype(wrb_unique)):int = 0
WrbEnum(Z:wrb_comparable(t), Y:[]t where t:subtype(wrb_enum)):int = 0
WrbOption(Z:wrb_comparable(t), Y:[]t where t:subtype(?int)):int = 0
WrbArray(Z:wrb_comparable(t), Y:[]t where t:subtype([]int)):int = 0
WrbTuple(Z:wrb_comparable(t), Y:[]t where t:subtype(tuple(int, logic))):int = 0
WrbAny(Z:wrb_any(t), Y:[]t where t:subtype(comparable)):int = 0
WrbCastable(Z:wrb_castable(t), Y:[]t where t:castable_subtype(wrb_base)):int = 0
WrbOfVariable(Z:wrb_comparable(u), Y:[]u, X:[]t where t:subtype(comparable), u:subtype(t)):int = 0
WrbOfLaterVariable(Z:wrb_comparable(u), Y:[]u, X:[]t where u:subtype(t), t:subtype(comparable)):int = 0

wrb_method(t:type) := class{ WrbMethod(Z:wrb_comparable(u), Y:[]u where u:subtype(comparable)):int = 0 }
wrb_method_of(t:subtype(comparable)) := class{ WrbMethodOf(Z:wrb_comparable(u), Y:[]u where u:subtype(t)):int = 0 }
