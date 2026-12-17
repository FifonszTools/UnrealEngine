# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A function type with a default in the type of a local, where the default names a parameter or a local, in the type of a parameter, and in a function type

# The review form: a type macro in a value domain whose default names a parameter
tma_F(X:int):int =
    L:?type{_(?Y:int = X):int} = false
    X

# The default names a local
tmb_F():int =
    Z:int = 1
    L:?type{_(?Y:int = Z):int} = false
    Z

# Two parameters, one with a default that names a local, and a class as the types
tmc_c := class{A:int = 0}
tmc_F(X:int):int =
    L:?type{_(C:tmc_c, ?Y:int = X):tmc_c} = false
    X

# An array as the type of the parameter with the default, and an option as the result
tmd_H(X:int):int =
    L:?type{_(?Y:[]int = array{X}):?int} = false
    X

# In an array, and a tuple of two
tmf_F(X:int):int =
    L:[]type{_(?Y:int = X):int} = array{}
    M:?tuple(int, type{_(?Y:float = 1.0 * X):float}) = false
    X

# In a class method, the default names a member through the parameter
tmg_c := class:
    A:int = 0
    F(X:int):int =
        L:?type{_(?Y:int = X):int} = false
        X + A

# A type variable of the function in the types
tmh_F(X:t where t:type):t =
    L:?type{_(?Y:t = X):t} = false
    X

# After a function written in the body, and in a block of an if
tmj_c := class<computes>{A:int = 0}
tmj_F(X:int):int =
    if (X > 0):
        L:?type{_(?Y:int = X, ?C:?tmj_c = false):[]tmj_c} = false
        X
    else:
        0

# A parametric class as a type, and an option of a map
tmk_p(t:type) := class{A:t}
tmk_F(X:int):int =
    L:?type{_(P:tmk_p(int), ?Y:int = X):[int]tmk_p(string)} = false
    X

# A parameter of a function whose type is a function type with a default
tna_F(X:int, G:type{_(?Y:int = 1):int}):int = G()

# The default names an earlier parameter of the function
tnb_F(X:int, G:type{_(?Y:int = X):int}):int = G()

# The default names a later parameter of the function
tnc_F(G:type{_(?Y:int = X):int}, X:int):int = G()

# In a method, the default calls a function of the module, in an option and an array
tnd_One()<computes>:int = 1
tnd_c := class:
    F(G:?type{_(?Y:int = tnd_One()):int}, H:[]type{_(A:int, ?B:string = "b"):string}):int = 1

# Two defaults in one function type and a parameter of the function with a default of its own
tng_F(G:type{_(?Y:int = 1, ?Z:float = 2.0):int}, ?K:int = 3):int = G() + K

# A type variable of the function as the type of the parameter with the default
tnh_F(X:t, G:type{_(?Y:[]t = array{}):t} where t:type):t = G()

# A function with effects as the type, and a default with an effect
tnj_Two()<transacts>:int = 2
tnj_F(G:type{_(?Y:int = tnj_Two())<transacts>:int})<transacts>:int = G()

# A parameter that is a function with a parameter whose type is a function type
tnn_F(G(H:type{_(?Z:int = 1):int}):int):int = 1

# In a tuple parameter
tnq_F(X:int, (A:int, G:type{_(?Y:int = 1):int})):int = G()

# In a named parameter with a default of its own
tnr_H(?Y:int = 1):int = Y
tnr_F(?G:type{_(?Y:int = 1):int} = tnr_H):int = G()

# A function type in a parameter of a function type whose default names a parameter
tpa_F(X:int):int =
    L:?type{_(G:type{_(?Z:int = X):int}):float} = false
    X

# The default names a local, and the outer function type has a default too
tpb_F():int =
    W:int = 2
    L:?type{_(G:type{_(?Z:int = W):int}, ?Y:int = W):float} = false
    W

# The inner default is a literal and the outer default names a local
tpc_F(X:int):int =
    L:?type{_(G:type{_(?Z:int = 1):int}, ?Y:int = X):float} = false
    X

# In an array and an option of the inner type, two inner defaults
tpg_F(X:int):int =
    L:?type{_(G:[]type{_(?Z:int = X, ?V:float = 1.0):int}, H:?type{_(?Z:int = X + 1):int}):float} = false
    X

# In the return type of the outer function type
tpl_F(X:int):int =
    L:?type{_(:int):type{_(?Z:int = X):int}} = false
    X

# Nested, no default, no local named
tqa_F(X:int):int =
    L:?type{_(G:type{_(B:int):int}):float} = false
    X

# Nested in a body, inner positional, the outer default names a local
tqf_F(X:int):int =
    L:?type{_(G:type{_(B:int):int}, ?Y:int = X):float} = false
    X

# Two function types of the same parameters in two parameters of a function type
tqi_F(X:int):int =
    L:?type{_(G:type{_(:int):int}, H:type{_(:int):int}, ?Y:int = X):float} = false
    X

# In the return type, the default names a local of the body
tqk_F():int =
    W:int = 1
    L:?type{_(:string):type{_(?Z:int = W):int}} = false
    W

# At module level, nested with no default, and data with one
tql_F(G:type{_(H:type{_(:int):int}):int}):int = 1
tql_D:?type{_(H:type{_(:int):int}):int} = false

# A function type in the default of a parameter of a function type
tqo_H(:int):int = 1
tqo_F(X:int):int =
    L:?type{_(?G:type{_(:int):int} = tqo_H, ?Y:int = X):float} = false
    X

# A function type in a function type in a method of a parametric class, over its parameter
tqp_c(t:type) := class:
    A:t
    F(X:t):t =
        L:?type{_(G:type{_(?Z:[]t = array{X}):t}):t} = false
        X
