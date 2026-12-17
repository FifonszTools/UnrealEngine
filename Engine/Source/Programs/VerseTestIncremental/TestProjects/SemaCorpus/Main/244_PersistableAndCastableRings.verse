# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Persistable types that name each other in either order, and castable_subtype of a type variable.

# A persistable struct with an array of a class that is persistable, the class last
rpc_t5 := module:
    rpc_s := struct<persistable>{rpc_X:[]rpc_c = array{}}
    rpc_c := class<final><persistable>{}

# A castable_subtype of a where variable
rpc_t7 := module:
    rpc_F(rpc_X:castable_subtype(t) where t:type):void = {}

# The variable bounded by a castable class
rpc_t7c := module:
    rpc_c := class<castable>{}
    rpc_F(rpc_X:castable_subtype(t) where t:subtype(rpc_c)):void = {}

# A persistable class with a member of a persistable struct that holds an option of the class
rpc_t12 := module:
    rpc_c := class<final><persistable>{rpc_X:rpc_s = rpc_s{}}
    rpc_s := struct<persistable>{rpc_Y:?rpc_c = false}

# The other order
rpc_t12o := module:
    rpc_s := struct<persistable>{rpc_Y:?rpc_c = false}
    rpc_c := class<final><persistable>{rpc_X:rpc_s = rpc_s{}}

# A persistable class with a member of an enum written after it
rpc_t15 := module:
    rpc_c := class<final><persistable>{rpc_X:rpc_e = rpc_e.rpc_A}
    rpc_e := enum<persistable>{rpc_A, rpc_B}
