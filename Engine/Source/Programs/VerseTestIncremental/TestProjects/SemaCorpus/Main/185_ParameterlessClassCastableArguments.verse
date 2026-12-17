# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Calls of a function with no parameters whose body is a class or interface, given to a parameter that is `castable_subtype`.

pca_e26p(t:castable_subtype(any)) := class{}
pca_e26() := class{PcaE26X:?pca_e26p(pca_e26()) = false}

pca_e27p(t:castable_subtype(any)) := class{}
pca_e27() := class{PcaE27X:pca_e27p(pca_e27()) = pca_e27p(pca_e27()){}}

pca_e35p(t:castable_subtype(any)) := class{}
pca_e35() := class<castable>{PcaE35X:?pca_e35p(pca_e35()) = false}

pca_e36p(t:castable_subtype(any)) := class{}
pca_e36() := interface{PcaE36M(PcaE36X:pca_e36p(pca_e36())):void}

pca_h05p(t:castable_subtype(any)) := class{}
pca_h05x := class{PcaH05X:?pca_h05p(pca_h05()) = false}
pca_h05() := class{}

pca_h06p(t:castable_subtype(any)) := class{}
PcaH06F(PcaH06X:pca_h06p(pca_h06())):void = {}
pca_h06() := class{}

pca_h07p(t:castable_subtype(any)) := class{}
pca_h07a := pca_h07p(pca_h07())
pca_h07() := class{}

pca_h08p(t:castable_subtype(any)) := class{}
pca_h08x := class{PcaH08X:?pca_h08p(pca_h08()) = false}
pca_h08() := interface{}

pca_h10m := module{pca_h10<public>() := class<public>{}}
pca_h10p(t:castable_subtype(any)) := class{}
PcaH10X:?pca_h10p(pca_h10m.pca_h10()) = false

pca_h15() := class<castable>{}
pca_h15p(t:castable_subtype(any)) := class{}
PcaH15X:?pca_h15p(pca_h15()) = false

pca_m01() := class{}
pca_m01p(t:castable_subtype(any)) := class{}
PcaM01F(PcaM01Y:pca_m01p(pca_m01())):void = {}

pca_m02() := class{}
pca_m02p(t:castable_subtype(pca_m02())) := class{}
PcaM02F(PcaM02Y:pca_m02p(pca_m02())):void = {}

pca_m03() := class{}
pca_m03p(t:castable_subtype(any)) := class{}
PcaM03Y:?pca_m03p(pca_m03()) = false

pca_m04() := class{}
pca_m04p(t:castable_subtype(pca_m04())) := class{}
PcaM04Y:?pca_m04p(pca_m04()) = false

pca_m10() := class{}
pca_m10p(t:castable_subtype(pca_m10())) := class{}
PcaM10F():void = {PcaM10Y:?pca_m10p(pca_m10()) = false}

pca_m12p(t:castable_subtype(any)) := class{}
pca_m12() := class{PcaM12M():?pca_m12p(pca_m12()) = false}

pca_m13p(t:castable_subtype(any)) := class{}
pca_m13() := class{PcaM13M():void = {PcaM13X:?pca_m13p(pca_m13()) = false}}

pca_m14() := class{}
pca_m14p(t:castable_subtype(pca_m14())) := class{PcaM14X:?t = false}
PcaM14F(PcaM14Y:pca_m14p(pca_m14())):?pca_m14() = PcaM14Y.PcaM14X

pca_m15() := class{PcaM15X:?pca_m15b = false}
pca_m15b := class{PcaM15Y:?pca_m15p(pca_m15()) = false}
pca_m15p(t:castable_subtype(any)) := class{}

pca_m16() := interface{}
pca_m16p(t:castable_subtype(pca_m16())) := class{}
PcaM16F(PcaM16Y:pca_m16p(pca_m16())):void = {}

pca_m17() := class<castable>{}
pca_m17p(t:castable_subtype(pca_m17())) := class{}
PcaM17F(PcaM17Y:pca_m17p(pca_m17())):void = {}

pca_m22() := class{}
pca_m22p(t:castable_subtype(pca_m22())) := class{}
pca_m22a := pca_m22p(pca_m22())

pca_m24() := class{}
pca_m24p(t:castable_subtype(pca_m24())) := class{}
PcaM24F():pca_m24p(pca_m24()) = pca_m24p(pca_m24()){}

pca_r23() := class<abstract>{}
pca_r23d := class(pca_r23()){}
pca_r23p(t:castable_subtype(pca_r23())) := class{}
PcaR23A:?pca_r23p(pca_r23d) = false
PcaR23B:?pca_r23p(pca_r23()) = false

pca_r24() := interface{}
pca_r24p(t:castable_subtype(any)) := class{}
PcaR24A:?pca_r24p(pca_r24()) = false

pca_r26() := class<concrete>{}
pca_r26p(t:castable_concrete_subtype(any)) := class{}
PcaR26A:?pca_r26p(pca_r26()) = false

pca_r29() := class{}
pca_r29p(t:castable_subtype(any)) := ?t
PcaR29A:pca_r29p(pca_r29()) = false

pca_r30() := class{}
pca_r30p(t:castable_subtype(any)) := class{}
pca_r30q(t:castable_subtype(any)) := class{PcaR30V:?pca_r30p(t) = false}
PcaR30A:?pca_r30q(pca_r30()) = false
