# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Instances of a recursive parametric interface or class over an instance of itself: in signatures, as the bound of a where variable over int or a class, as a super type with the member overridden, and with the member read in a body.

# No where variable
rro_s2 := module:
    rro_q0(t:type) := interface{rro_V:rro_q0(t)}
    rro_F(rro_X:rro_q0(rro_q0(int))):rro_q0(rro_q0(int)) = rro_X

# The instance over int
rro_s3 := module:
    rro_q0(t:type) := interface{rro_V:rro_q0(t)}
    rro_F(rro_X:u where u:subtype(rro_q0(int))):rro_q0(int) = rro_X

# The class, no where variable
rro_s5 := module:
    rro_p0(t:type) := class{rro_W:?rro_p0(t) = false}
    rro_F(rro_X:rro_p0(rro_p0(int))):rro_p0(rro_p0(int)) = rro_X

# The instance over a class
rro_s6 := module:
    rro_q0(t:type) := interface{rro_V:rro_q0(t)}
    rro_e := class{}
    rro_F(rro_X:u where u:subtype(rro_q0(rro_e))):rro_q0(rro_e) = rro_X

# Data of the instance over an instance, read
rro_s8 := module:
    rro_q0(t:type) := interface{rro_V:rro_q0(t)}
    rro_F(rro_X:rro_q0(rro_q0(int))):rro_q0(rro_q0(int)) = rro_X.rro_V

# Two parameters of the instance over an instance, one returned
rro_s9 := module:
    rro_q0(t:type) := interface{rro_V:rro_q0(t)}
    rro_F(rro_X:rro_q0(rro_q0(int)), rro_Y:rro_q0(rro_q0(int)), rro_B:logic):rro_q0(rro_q0(int)) = if (rro_B?) then rro_X else rro_Y

# A class that implements the instance over an instance
rro_s12 := module:
    rro_q0(t:type) := interface{rro_V:?rro_q0(t)}
    rro_c := class(rro_q0(rro_q0(int))){rro_V<override>:?rro_q0(rro_q0(int)) = false}

# A member that is a tuple of the parameter and the instance, read through an instance over an instance
rro_v1 := module:
    rro_q0(t:type) := interface{rro_W:tuple(t, rro_q0(t))}
    rro_F(rro_X:rro_q0(rro_q0(int))):tuple(rro_q0(int), rro_q0(rro_q0(int))) = rro_X.rro_W

# The same over int
rro_v2 := module:
    rro_q0(t:type) := interface{rro_W:tuple(t, rro_q0(t))}
    rro_F(rro_X:rro_q0(int)):tuple(int, rro_q0(int)) = rro_X.rro_W

# A parametric class inherits the recursive class over an instance of itself and overrides the member
rro_v3 := module:
    rro_p0(t:type) := class<abstract>{rro_N:rro_p0(t)}
    rro_p1(t:type) := class<abstract>(rro_p0(rro_p0(int))){rro_N<override>:rro_p0(rro_p0(int))}

# A plain class does
rro_v4 := module:
    rro_p0(t:type) := class{rro_N:?rro_p0(t) = false}
    rro_c := class(rro_p0(rro_p0(int))){rro_N<override>:?rro_p0(rro_p0(int)) = false}

# A plain class does, over int
rro_v5 := module:
    rro_p0(t:type) := class{rro_N:?rro_p0(t) = false}
    rro_c := class(rro_p0(int)){rro_N<override>:?rro_p0(int) = false}

# The parametric class over its own parameter
rro_v6 := module:
    rro_p0(t:type) := class<abstract>{rro_N:rro_p0(t)}
    rro_p1(t:type) := class<abstract>(rro_p0(rro_p0(t))){rro_N<override>:rro_p0(rro_p0(t))}

# The member read, the instance over a class
rro_v7 := module:
    rro_q0(t:type) := interface{rro_W:tuple(t, rro_q0(t))}
    rro_e := class{}
    rro_F(rro_X:rro_q0(rro_e)):tuple(rro_e, rro_q0(rro_e)) = rro_X.rro_W

# The member read, an option of the instance
rro_v8 := module:
    rro_q0(t:type) := interface{rro_W:?rro_q0(t)}
    rro_F(rro_X:rro_q0(rro_q0(int))):?rro_q0(rro_q0(int)) = rro_X.rro_W

# The member read, an array of the instance
rro_v9 := module:
    rro_q0(t:type) := interface{rro_W:[]rro_q0(t)}
    rro_F(rro_X:rro_q0(rro_q0(int))):[]rro_q0(rro_q0(int)) = rro_X.rro_W

# The member is the parameter alone
rro_v11 := module:
    rro_q0(t:type) := interface{rro_W:t, rro_V:rro_q0(t)}
    rro_F(rro_X:rro_q0(rro_q0(int))):rro_q0(int) = rro_X.rro_W

# An interface in place of the class of v4
rro_v12 := module:
    rro_q0(t:type) := interface{rro_N:?rro_q0(t)}
    rro_c := class(rro_q0(rro_q0(int))){rro_N<override>:?rro_q0(rro_q0(int)) = false}
