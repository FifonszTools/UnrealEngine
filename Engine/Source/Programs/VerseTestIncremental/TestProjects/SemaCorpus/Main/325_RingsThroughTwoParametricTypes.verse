# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Rings through two parametric types and a plain class: a parametric interface or class holds an instance of a parametric class, which holds or is inherited by a class that inherits an instance of the first. Every order of the three definitions.

# A parametric interface holds an instance of a parametric class that holds a class that inherits an instance of the interface: order qpc
rtp_n1 := module:
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(int)}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}

# A parametric interface holds an instance of a parametric class that holds a class that inherits an instance of the interface: order qcp
rtp_n2 := module:
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(int)}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}

# A parametric interface holds an instance of a parametric class that holds a class that inherits an instance of the interface: order pqc
rtp_n3 := module:
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(int)}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}

# A parametric interface holds an instance of a parametric class that holds a class that inherits an instance of the interface: order pcq
rtp_n4 := module:
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(int)}

# A parametric interface holds an instance of a parametric class that holds a class that inherits an instance of the interface: order cqp
rtp_n5 := module:
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(int)}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}

# A parametric interface holds an instance of a parametric class that holds a class that inherits an instance of the interface: order cpq
rtp_n6 := module:
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(int)}

# The interface holds the instance over its parameter: order qpc
rtp_n7 := module:
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(t)}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}

# The interface holds the instance over its parameter: order qcp
rtp_n8 := module:
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(t)}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}

# The interface holds the instance over its parameter: order pqc
rtp_n9 := module:
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(t)}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}

# The interface holds the instance over its parameter: order pcq
rtp_n10 := module:
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(t)}

# The interface holds the instance over its parameter: order cqp
rtp_n11 := module:
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(t)}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}

# The interface holds the instance over its parameter: order cpq
rtp_n12 := module:
    rtp_c2 := class(rtp_q0(int)){rtp_N<override>:?rtp_p0(int) = false}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_q0(t:type) := interface{rtp_N:?rtp_p0(t)}

# The instance of the parametric class is the argument of the super type: order qpc
rtp_n13 := module:
    rtp_q0(t:type) := interface{}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_c2 := class(rtp_q0(rtp_p0(int))){}

# The instance of the parametric class is the argument of the super type: order qcp
rtp_n14 := module:
    rtp_q0(t:type) := interface{}
    rtp_c2 := class(rtp_q0(rtp_p0(int))){}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}

# The instance of the parametric class is the argument of the super type: order pqc
rtp_n15 := module:
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_q0(t:type) := interface{}
    rtp_c2 := class(rtp_q0(rtp_p0(int))){}

# The instance of the parametric class is the argument of the super type: order pcq
rtp_n16 := module:
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_c2 := class(rtp_q0(rtp_p0(int))){}
    rtp_q0(t:type) := interface{}

# The instance of the parametric class is the argument of the super type: order cqp
rtp_n17 := module:
    rtp_c2 := class(rtp_q0(rtp_p0(int))){}
    rtp_q0(t:type) := interface{}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}

# The instance of the parametric class is the argument of the super type: order cpq
rtp_n18 := module:
    rtp_c2 := class(rtp_q0(rtp_p0(int))){}
    rtp_p0(t:type) := class{rtp_V:?rtp_c2 = false}
    rtp_q0(t:type) := interface{}

# The parametric class inherits the class: order qpc
rtp_n19 := module:
    rtp_q0(t:type) := class<abstract>{rtp_N:?rtp_p0(int) = false}
    rtp_p0(t:type) := class(rtp_c2){}
    rtp_c2 := class(rtp_q0(int)){}

# The parametric class inherits the class: order qcp
rtp_n20 := module:
    rtp_q0(t:type) := class<abstract>{rtp_N:?rtp_p0(int) = false}
    rtp_c2 := class(rtp_q0(int)){}
    rtp_p0(t:type) := class(rtp_c2){}

# The parametric class inherits the class: order pqc
rtp_n21 := module:
    rtp_p0(t:type) := class(rtp_c2){}
    rtp_q0(t:type) := class<abstract>{rtp_N:?rtp_p0(int) = false}
    rtp_c2 := class(rtp_q0(int)){}

# The parametric class inherits the class: order pcq
rtp_n22 := module:
    rtp_p0(t:type) := class(rtp_c2){}
    rtp_c2 := class(rtp_q0(int)){}
    rtp_q0(t:type) := class<abstract>{rtp_N:?rtp_p0(int) = false}

# The parametric class inherits the class: order cqp
rtp_n23 := module:
    rtp_c2 := class(rtp_q0(int)){}
    rtp_q0(t:type) := class<abstract>{rtp_N:?rtp_p0(int) = false}
    rtp_p0(t:type) := class(rtp_c2){}

# The parametric class inherits the class: order cpq
rtp_n24 := module:
    rtp_c2 := class(rtp_q0(int)){}
    rtp_p0(t:type) := class(rtp_c2){}
    rtp_q0(t:type) := class<abstract>{rtp_N:?rtp_p0(int) = false}
