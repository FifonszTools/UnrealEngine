# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The dependencies of a definition: a definition may not be more accessible than the classes, enumerations and parametric types its type, its signature or the type it names has. Every definition here is valid, beside each rule of the check: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# Public types, and internal ones
dp_pub<public> := class{}
dp_pub_struct<public> := struct{}
dp_pub_iface<public> := interface{}
dp_pub_enum<public> := enum{DpOne, DpTwo}
dp_int := class{}
dp_int_enum := enum{DpThree}

# Public data, functions and type aliases that depend on public types, in each place of a type
DpData<public>:?dp_pub = false
DpArray<public>:[]dp_pub_struct = array{}
DpMap<public>:[dp_pub_enum]?dp_pub_iface = map{}
DpTuple<public>:tuple(?dp_pub, int) = (false, 0)
DpFunction<public>(X:dp_pub, Y:?dp_pub_iface):dp_pub_enum = dp_pub_enum.DpOne
DpFunctionType<public>(F:dp_pub->dp_pub_struct):void = {}
DpBuiltIn<public>(X:int, Y:[]string, Z:comparable):?float = false
dp_alias<public> := []dp_pub
dp_alias_of_alias<public> := ?dp_alias
DpThroughAlias<public>:dp_alias = array{}

# Internal definitions that depend on internal types
DpInternal:?dp_int = false
DpInternalFunction(X:dp_int):dp_int_enum = dp_int_enum.DpThree
dp_internal_alias := []dp_int

# An internal alias of a public class is no dependency: the class is
dp_hidden_alias := dp_pub
DpNamesAlias<public>:?dp_hidden_alias = false

# The members of a public class, each as accessible as its level says, and a public member of an internal class
dp_pub_holder<public> := class:
    DpPublicMember<public>:?dp_pub = false
    DpProtectedMember<protected>:?dp_pub = false
    DpInternalMember:?dp_int = false
    DpPrivateMember<private>:?dp_int = false
    DpMethod<public>(X:dp_pub):?dp_pub = false
    DpInternalMethod(X:dp_int):void = {}
dp_int_holder := class{DpMember<public>:?dp_int = false, DpMethod<public>(X:dp_int):void = {}}

# A super type is no dependency, and a member that overrides one has the level of what it overrides
dp_base := class{DpV():?dp_int = false, DpW<public>():?dp_pub = false}
dp_sub<public> := class(dp_base){DpV<override>():?dp_int = false, DpW<override>():?dp_pub = false}

# A public class of a public module, and a public class of an internal module that a definition of that module and an internal definition name
dp_mod<public> := module{dp_in_mod<public> := class{}, dp_in_mod_int := class{}, DpInMod<public>:?dp_in_mod = false, DpInModInt:?dp_in_mod_int = false}
dp_mod_int := module{dp_in_int_mod<public> := class{}, DpInIntMod<public>:?dp_in_int_mod = false}
DpNamesMod<public>:?dp_mod.dp_in_mod = false
DpNamesIntMod:?dp_mod_int.dp_in_int_mod = false

# A scoped definition that depends on a scoped class
dp_scope_mod := module{}
dp_scoped<scoped{dp_scope_mod}> := class{}
DpScoped<scoped{dp_scope_mod}>:?dp_scoped = false

# Parametric types: a public one and its arguments, the members of its class, and a type parameter with a bound
dp_param<public>(t:type) := class{DpItem<public>:?t = false, DpOther<public>:?dp_pub = false, DpTake<public>(X:t):?t = false}
dp_bound<public>(t:subtype(dp_pub)) := class{}
dp_param_int(t:type) := class{}
DpInstance<public>:?dp_param(dp_pub) = false
DpInstanceFunction<public>(X:dp_param(int)):?dp_param(dp_pub_enum) = false
DpInstanceAlias<public> := dp_param(dp_pub_struct)
DpInternalInstance:?dp_param_int(dp_int) = false

# What the check does not visit: the arguments of an instance that is the type of a parameter, the bound of a type variable of a `where`, the default value of a parameter, and a local
DpArgumentOfParameter<public>(X:dp_param(dp_int)):void = {}
DpWhere<public>(X:t where t:subtype(dp_int)):void = {}
DpDefault:int = 1
DpNamed<public>(?X:int = DpDefault):void = {}
DpBody<public>():void =
    Local:?dp_int = false
