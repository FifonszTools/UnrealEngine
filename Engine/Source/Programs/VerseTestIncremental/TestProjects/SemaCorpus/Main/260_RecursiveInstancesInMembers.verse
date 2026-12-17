# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Instances of recursive parametric classes in the types of members of parametric interfaces and of their overrides: over int, over the interface's parameter, over the class that inherits the interface, over other classes; read in bodies. Each program in two orders where the order could matter.

# The member of a parametric interface is an instance of a recursive parametric class over int, overridden
rri_r1 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:rri_p0(int)}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# The member is the instance over the interface's parameter
rri_r2 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:rri_p0(t)}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# The interface is not parametric
rri_r3 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0 := interface{rri_V:rri_p0(int)}
    rri_c0 := class(rri_q0){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# A parametric base class in place of the interface
rri_r4 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := class<abstract>{rri_V:rri_p0(int)}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# An option of the instance
rri_r5 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(int) = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(int) = false}

# The parametric class holds its parameter only
rri_r6 := module:
    rri_p0(t:type) := class{rri_W:?t = false}
    rri_q0(t:type) := interface{rri_V:rri_p0(int)}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# The instance in the signature of an overridden function
rri_r7 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V(rri_X:rri_p0(int)):void}
    rri_c0 := class(rri_q0(int)){rri_V<override>(rri_X:rri_p0(int)):void = {}}

# No override: a body reads the member of an instance of the interface
rri_r8 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:rri_p0(int)}
    rri_F(rri_X:rri_q0(int)):rri_p0(int) = rri_X.rri_V

# A parametric class holds the instance over its parameter, read in a body
rri_r9 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := class{rri_V:rri_p0(t) = rri_p0(t){}}
    rri_F(rri_X:rri_q0(int)):rri_p0(int) = rri_X.rri_V

# The override narrows any to the instance
rri_r10 := module:
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:any}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# The recursion through an array
rri_r12 := module:
    rri_p0(t:type) := class{rri_W:[]rri_p0(t) = array{}}
    rri_q0(t:type) := interface{rri_V:rri_p0(t)}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(int) = rri_p0(int){}}

# The argument is the class that inherits the interface; the parametric class holds its parameter only
rri_r13 := module:
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(rri_c0) = rri_p0(rri_c0){}}
    rri_p0(t:type) := class{rri_W:?t = false}
    rri_q0(t:type) := interface{rri_V:rri_p0(rri_c0)}

# The argument is the class that inherits the interface; the parametric class holds its parameter only, in the reverse order
rri_r14 := module:
    rri_q0(t:type) := interface{rri_V:rri_p0(rri_c0)}
    rri_p0(t:type) := class{rri_W:?t = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(rri_c0) = rri_p0(rri_c0){}}

# The argument is the inheriting class; the parametric class is empty
rri_r15 := module:
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(rri_c0) = rri_p0(rri_c0){}}
    rri_p0(t:type) := class{}
    rri_q0(t:type) := interface{rri_V:rri_p0(rri_c0)}

# The argument is the inheriting class; the parametric class is empty, in the reverse order
rri_r16 := module:
    rri_q0(t:type) := interface{rri_V:rri_p0(rri_c0)}
    rri_p0(t:type) := class{}
    rri_c0 := class(rri_q0(int)){rri_V<override>:rri_p0(rri_c0) = rri_p0(rri_c0){}}

# The argument is the inheriting class; the interface is not parametric
rri_r17 := module:
    rri_c0 := class(rri_q0){rri_V<override>:rri_p0(rri_c0) = rri_p0(rri_c0){}}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0 := interface{rri_V:rri_p0(rri_c0)}

# The argument is the inheriting class; the interface is not parametric, in the reverse order
rri_r18 := module:
    rri_q0 := interface{rri_V:rri_p0(rri_c0)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0){rri_V<override>:rri_p0(rri_c0) = rri_p0(rri_c0){}}

# The argument is the inheriting class; no override
rri_r19 := module:
    rri_c0 := class(rri_q0(int)){}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_c0) = false}

# The argument is the inheriting class; no override, in the reverse order
rri_r20 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_c0) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0(int)){}

# The argument is the inheriting class through the interface's parameter
rri_r21 := module:
    rri_c0 := class(rri_q0(rri_c0)){rri_V<override>:?rri_p0(rri_c0) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(t)}

# The argument is the inheriting class through the interface's parameter, in the reverse order
rri_r22 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(t)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0(rri_c0)){rri_V<override>:?rri_p0(rri_c0) = false}

# The argument is the inheriting class; an option of an instance of a class that holds its parameter
rri_r23 := module:
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_c0) = false}
    rri_p0(t:type) := class{rri_W:?t = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_c0)}

# The argument is the inheriting class; an option of an instance of a class that holds its parameter, in the reverse order
rri_r24 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_c0)}
    rri_p0(t:type) := class{rri_W:?t = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_c0) = false}

# The argument is an unrelated class
rri_r25 := module:
    rri_d := class{}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}

# The argument is an unrelated class, in the reverse order
rri_r26 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_d := class{}

# The argument is an interface
rri_r27 := module:
    rri_d := interface{}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}

# The argument is an interface, in the reverse order
rri_r28 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_d := interface{}

# The argument is a struct
rri_r29 := module:
    rri_d := struct{}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}

# The argument is a struct, in the reverse order
rri_r30 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_d := struct{}

# The argument is an array of int
rri_r31 := module:
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0([]int) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0([]int)}

# The argument is an array of int, in the reverse order
rri_r32 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0([]int)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0([]int) = false}

# No override: a body compares
rri_r33 := module:
    rri_d := class{}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}
    rri_F(rri_X:rri_q0(int)):?rri_p0(rri_d) = rri_X.rri_V

# No override: a body compares, in the reverse order
rri_r34 := module:
    rri_F(rri_X:rri_q0(int)):?rri_p0(rri_d) = rri_X.rri_V
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_d := class{}

# No parametric interface: two written instances compared
rri_r35 := module:
    rri_d := class{}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_F(rri_X:?rri_p0(rri_d)):?rri_p0(rri_d) = rri_X

# No parametric interface: two written instances compared, in the reverse order
rri_r36 := module:
    rri_F(rri_X:?rri_p0(rri_d)):?rri_p0(rri_d) = rri_X
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_d := class{}

# A parametric class holds it, read through an instance
rri_r37 := module:
    rri_d := class{}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := class{rri_V:?rri_p0(rri_d) = false}
    rri_F(rri_X:rri_q0(int)):?rri_p0(rri_d) = rri_X.rri_V

# A parametric class holds it, read through an instance, in the reverse order
rri_r38 := module:
    rri_F(rri_X:rri_q0(int)):?rri_p0(rri_d) = rri_X.rri_V
    rri_q0(t:type) := class{rri_V:?rri_p0(rri_d) = false}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_d := class{}

# A function of the parametric interface returns it
rri_r39 := module:
    rri_d := class{}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_q0(t:type) := interface{rri_V():?rri_p0(rri_d)}
    rri_F(rri_X:rri_q0(int)):?rri_p0(rri_d) = rri_X.rri_V()

# A function of the parametric interface returns it, in the reverse order
rri_r40 := module:
    rri_F(rri_X:rri_q0(int)):?rri_p0(rri_d) = rri_X.rri_V()
    rri_q0(t:type) := interface{rri_V():?rri_p0(rri_d)}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_d := class{}

# A type function
rri_r41 := module:
    rri_d := class{}
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_f(t:type) := ?rri_p0(rri_d)
    rri_F(rri_X:rri_f(int)):?rri_p0(rri_d) = rri_X

# A type function, in the reverse order
rri_r42 := module:
    rri_F(rri_X:rri_f(int)):?rri_p0(rri_d) = rri_X
    rri_f(t:type) := ?rri_p0(rri_d)
    rri_p0(t:type) := class{rri_W:?rri_p0(t) = false}
    rri_d := class{}

# The recursion through an array
rri_r43 := module:
    rri_d := class{}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_p0(t:type) := class{rri_W:[]rri_p0(t) = array{}}
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}

# The recursion through an array, in the reverse order
rri_r44 := module:
    rri_q0(t:type) := interface{rri_V:?rri_p0(rri_d)}
    rri_p0(t:type) := class{rri_W:[]rri_p0(t) = array{}}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_p0(rri_d) = false}
    rri_d := class{}

# A parametric interface that names itself in a function
rri_r45 := module:
    rri_d := class{}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_r0(rri_d) = false}
    rri_r0(t:type) := interface{rri_W():?rri_r0(t)}
    rri_q0(t:type) := interface{rri_V:?rri_r0(rri_d)}

# A parametric interface that names itself in a function, in the reverse order
rri_r46 := module:
    rri_q0(t:type) := interface{rri_V:?rri_r0(rri_d)}
    rri_r0(t:type) := interface{rri_W():?rri_r0(t)}
    rri_c0 := class(rri_q0(int)){rri_V<override>:?rri_r0(rri_d) = false}
    rri_d := class{}
