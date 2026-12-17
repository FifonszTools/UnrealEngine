# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Strings with interpolants of three and more parts: as arguments, elements, conditions and results, with interpolants that may fail, that are empty, comments, strings and calls

# Strings with interpolants as arguments and as the elements of an array
isp_d_G(S:string, T:string):string = S + T
isp_d_F(X:int):string = isp_d_G("a{X}b{X}", "{X}c{X}d")
isp_d_H(X:int, Y:float):[]string = array{"a{X}", "{X}b{Y}c", "{Y}{X}{Y}{X}"}

# Interpolants that may fail, in a function that may fail
isp_e_F(Xs:[]int)<decides><transacts>:string = "a{Xs[0]}b{Xs[1]}c"
isp_e_G(Xs:[]int):string = isp_e_F[Xs] or "none {Xs.Length} of them"

# Interpolants that are empty and that are comments, between ones that are not
isp_f_F(X:int):string = "a{<# c #>}b{X}c{}d{X}e{ }"

# Strings with interpolants in the condition of an `if` and in the body of a `for`
isp_g_F(X:int):int = if ("a{X}b{X}" = "a1b1") then 1 else 0
isp_g_G(Xs:[]int):[]string = for (X : Xs) { "x{X}y{X}z" }

# A string in an interpolant, each of several parts
isp_h_F(X:int, Y:float):string = "a{"b{X}c{Y}d"}e{X}f"

# Interpolants that are arithmetic, a call, a member and a value of an option
isp_i_c := class{V:int = 1}
isp_i_G(X:int):int = X + 1
isp_i_F(X:int, Y:int, Xs:[]int, C:isp_i_c, O:?int):string = "sum {X + Y} length {Xs.Length} call {isp_i_G(X)} member {C.V} or {O? or 0}"

# A `var` string that strings with interpolants are added to
isp_j_F(Xs:[]int)<transacts>:string =
    var S:string = ""
    for (X : Xs, Y := X * 2):
        set S += "{X},{Y};"
    set S = "[{S}] {Xs.Length}"
    S

# Strings with interpolants in an option, a tuple and a map
isp_k_F(X:int):?string = option{"a{X}b{X}"}
isp_k_G(X:int, Y:float):tuple(string, string) = ("{X}a{Y}", "a{X}b{Y}c")
isp_k_H(X:int):[string]int = map{"k{X}v{X}" => X}

# A string with interpolants as the value of a local with a type and as a result of a `case`
isp_l_e := enum{One, Two}
isp_l_F(E:isp_l_e, X:int):string =
    Prefix:string = "p{X}q{X}"
    case (E):
        isp_l_e.One => "{Prefix} one {X} "
        isp_l_e.Two => "{Prefix} two {X} {X}"
