# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Calls of constructor functions in archetypes of instances of parametric classes

# The archetype of an instance calls a constructor function with a type variable
cwa_p(t:type) := class{A:t, B:int = 0}
cwa_Make<constructor>(X:t where t:type)<transacts> := cwa_p(t){A := X}
cwa_Make2<constructor>(X:int)<transacts> := cwa_p(int):
    B := X
    cwa_Make<constructor>(X)
cwa_Use()<transacts>:int = cwa_Make2(1).B

# The archetype of an instance of a sub class calls the constructor of its super class
cwc_p(t:type) := class{A:t}
cwc_d(t:type) := class(cwc_p(t)){C:int = 0}
cwc_Make<constructor>(X:t where t:type)<transacts> := cwc_p(t){A := X}
cwc_MakeD<constructor>(X:t where t:type)<transacts> := cwc_d(t){C := 1, cwc_Make<constructor>(X)}
cwc_Use()<transacts>:int = cwc_MakeD(2).A + cwc_MakeD("a").C

# A class that is no parametric type under an instance calls the instance's constructor
cwf_p(t:type) := class{A:t}
cwf_e := class(cwf_p(int)){C:int = 0}
cwf_Make<constructor>(X:t where t:type)<transacts> := cwf_p(t){A := X}
cwf_MakeE<constructor>(X:int)<transacts> := cwf_e{C := X, cwf_Make<constructor>(X)}
cwf_Use()<transacts>:int = cwf_MakeE(1).A

# The constructor call in the archetype of an instance that is a value of a body, with a declared return type
cwi_p(t:type) := class{A:t, B:int = 0}
cwi_Make<constructor>(X:t where t:type)<transacts> := cwi_p(t){A := X}
cwi_Use(X:string)<transacts>:cwi_p(string) = cwi_p(string){B := 2, cwi_Make<constructor>(X)}

# A member of the sub class is given beside the constructor of the super class, two levels
cwl_p(t:type) := class{A:t}
cwl_d(t:type) := class(cwl_p(t)){C:int}
cwl_e(t:type) := class(cwl_d(t)){D:int}
cwl_Make<constructor>(X:t where t:type)<transacts> := cwl_p(t){A := X}
cwl_MakeD<constructor>(X:t where t:type)<transacts> := cwl_d(t){C := 1, cwl_Make<constructor>(X)}
cwl_MakeE<constructor>(X:string)<transacts> := cwl_e(string){D := 2, cwl_MakeD<constructor>(X)}
cwl_Use()<transacts>:int = cwl_MakeE("a").C + cwl_MakeE("b").D + cwl_MakeE("c").A.Length

# A constructor function with a type variable in the archetype of a class that is no parametric type
cwm_c := class{A:int, B:int = 0}
cwm_Make<constructor>(X:t where t:type)<transacts> := cwm_c{A := 1}
cwm_Make2<constructor>(X:int)<transacts> := cwm_c{B := X, cwm_Make<constructor>("x")}
cwm_Use()<transacts>:int = cwm_Make2(1).A
