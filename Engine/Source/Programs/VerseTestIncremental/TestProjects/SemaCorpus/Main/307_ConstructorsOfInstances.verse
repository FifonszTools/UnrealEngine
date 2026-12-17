# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Constructor functions with no return type whose body is the archetype of an instance of a parametric class

# A constructor function of an instance of a parametric class
cta_p(t:type) := class{Elements:[]t = array{}}
cta_Make<constructor>(First:int)<transacts> := cta_p(int):
    Elements := array{First}
cta_Use()<transacts>:int = cta_Make(1).Elements.Length

# A constructor function with a type variable, its result as a declared type
ctb_p(t:type) := class{Elements:[]t = array{}}
ctb_Make<constructor>(First:t where t:type)<transacts> := ctb_p(t):
    Elements := array{First}
ctb_Use()<transacts><decides>:string =
    S:ctb_p(string) = ctb_Make("a")
    S.Elements[0]

# Two parameters and two type variables
ctd_pair(t:type, u:type) := class{First:t, Second:u}
ctd_Make<constructor>(A:t, B:u where t:type, u:type)<transacts> := ctd_pair(t, u){First := A, Second := B}
ctd_Swap<constructor>(A:t, B:u where t:type, u:type)<transacts> := ctd_pair(u, t){First := B, Second := A}
ctd_Use()<transacts>:int = ctd_Swap("a", 2).First + ctd_Make(1, "b").First

# An instance of a sub class of an instance
ctg_p(t:type) := class{Elements:[]t = array{}}
ctg_d(t:type) := class(ctg_p(t)){Count:int = 0}
ctg_Make<constructor>(X:t where t:type)<transacts> := ctg_d(t){Elements := array{X}, Count := 1}
ctg_Use()<transacts>:ctg_p(int) = ctg_Make(1)

# A constructor function with a parameter that has a default, and a named one
ctj_p(t:type) := class{A:t, B:int = 0}
ctj_Make<constructor>(X:string, ?Extra:int = 3)<transacts> := ctj_p(string){A := X, B := Extra}
ctj_Use()<transacts>:int = ctj_Make("a").B + ctj_Make("b", ?Extra := 4).B

# A bounded type variable
ctk_p(t:subtype(comparable)) := class{A:t}
ctk_Make<constructor>(X:t where t:subtype(comparable))<transacts> := ctk_p(t){A := X}
ctk_Use()<transacts><decides>:void = ctk_Make(1).A = 1

# The result of a constructor of an instance, held against an instance of a wider argument
cva_p(t:type) := class{A:t}
cva_Make<constructor>(X:int)<transacts> := cva_p(int){A := X}
cva_Use()<transacts>:cva_p(any) = cva_Make(1)

# The archetype of an alias of an instance
cve_p(t:type) := class{A:t}
cve_c := cve_p(int)
cve_Make<constructor>(X:int)<transacts> := cve_c{A := X}
cve_Use()<transacts>:int = cve_Make(1).A + 1

# A type variable: the result of each call is of its own instance
cvf_p(t:type) := class{A:t}
cvf_Make<constructor>(X:t where t:type)<transacts> := cvf_p(t){A := X}
cvf_Use()<transacts>:int =
    P:cvf_p(string) = cvf_Make("a")
    Q:cvf_p(int) = cvf_Make(1)
    Q.A + P.A.Length
