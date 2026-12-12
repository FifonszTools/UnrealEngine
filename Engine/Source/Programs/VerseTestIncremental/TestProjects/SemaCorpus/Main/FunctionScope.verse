# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The scope of a function: the parameters and type variables of its signature, and the names of the module seen from it.
# Every fact and identifier `semacompare Main` lists of this file is expected to be `same`.

fn_scope_class := class {}
fn_scope_alias := type

# An explicit type parameter, used after it
FnScopeExplicit(t:type, X:t):t = X
FnScopeExplicitTwo(t:type, u:type, X:t, Y:u):u = Y
FnScopeExplicitAlias(t:fn_scope_alias, X:t):t = X
FnScopeExplicitSubtype(t:subtype(fn_scope_class), X:t):t = X
FnScopeExplicitCastable(t:castable_subtype(fn_scope_class), X:t):t = X
FnScopeExplicitInTuple((t:type, X:t), Y:t):t = X

# A type variable of `where`, used before it and in the result
FnScopeWhere(X:t where t:type):t = X
FnScopeWhereTwice(X:t, Y:[]t where t:type):t = X
FnScopeWhereTwo(X:a, Y:b where a:type, b:type):a = X
FnScopeWhereBound(X:t where t:subtype(comparable)):t = X
FnScopeWhereBoundClass(X:t where t:subtype(fn_scope_class)):t = X
FnScopeWhereInTuple((A:t, B:[]t), C:t where t:type):t = A
FnScopeExplicitBoundByWhere(t:subtype(v), X:t where v:type):t = X

# A name of the module, from the function's scope
FnScopeOuter(X:fn_scope_class, Y:t where t:type):fn_scope_class = X
FnScopeOuterAlias(X:fn_scope_alias, t:type):fn_scope_alias = X

# A parameter that is a function has no scope of its own: its types see the function's
FnScopeFunctionParam(G(:int):int):int = 1
FnScopeFunctionParamOfExplicit(t:type, G(:t):t, X:t):t = G(X)
FnScopeFunctionParamOfWhere(G(:t):t, X:t where t:type):t = G(X)

# The function of a function type has a scope inside the function's
FnScopeType(X:type{_(:int):int}):int = 1
FnScopeTypeOfExplicit(t:type, X:type{_(:t):t}, Y:t):t = X(Y)
FnScopeTypeOfWhere(X:type{_(:t):t}, Y:t where t:type):t = X(Y)
FnScopeTypeOwnWhere(X:type{_(Y:v where v:type):v}):int = 1
FnScopeTypeOwnExplicit(t:type, X:type{_(A:t, a:type, B:a):a}):int = 1
FnScopeTypeNamedParam(X:type{_(Y:int, Z:t):t}, W:t where t:type):t = W
