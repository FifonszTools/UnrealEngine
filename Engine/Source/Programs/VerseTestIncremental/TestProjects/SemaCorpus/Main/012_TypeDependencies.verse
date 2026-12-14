# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Definitions whose types name each other with no ring (ProjectTypeDependenciesQuery).
# A ring is an error in the Legacy compiler, so none is here.

# A chain of type aliases, each declared before what it names
chain_first := chain_second
chain_second := chain_third
chain_third := int
ChainFirst:chain_first = 0
ChainSecond:?chain_second = false

# Two type aliases that name one third
diamond_left := []diamond_base
diamond_right := ?diamond_base
diamond_base := float
diamond_top := tuple(diamond_left, diamond_right)
DiamondTop:?diamond_top = false

# A class whose body names a type alias of it: the type of a class does not depend on its body
node_class := class{Next:?node_alias = false}
node_alias := node_class
NodeAlias:?node_alias = false

# A type alias of an instance whose argument is a type alias, and a function whose signature names both
dep_box(t:type) := class{}
dep_arg := []int
dep_instance := dep_box(dep_arg)
DepInstance:?dep_instance = false
DepFunction(X:dep_instance, Y:dep_arg):dep_instance = X

# A function whose body, and not its signature, names what names it
DepBody(X:int):int = DepUser(X)
DepUser(X:int):dep_int = X
dep_int := int

# A parameter's default value names a function whose signature names a type alias
DepDefaultValue()<computes>:dep_int = 0
DepDefault(?X:int = DepDefaultValue()):dep_int = X

# A function type in a type alias names other type aliases
dep_function := type{_(:dep_arg, :node_alias):dep_int}
DepFunctionType:?dep_function = false

# A default value in a type alias names a function whose signature names the type alias: a default value is not read to know a type
dep_cyc := type{_(?Z:int = DepCyc(false)):int}
DepCyc(F:?dep_cyc)<computes>:int = 0
DepCycUse:?dep_cyc = false
