# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What the definitions of package Constraint constrain, scope by scope: each has one definition here, an overload the one of its type.

# A method the class overrides, and one it inherits
cl_base<public> := class:
    Count<public>():int = 0
    Name<public>():int = 1

cl_sub<public> := class(cl_base):
    Count<override>():int = 2

# Overloaded methods, each by its type, one over a class of the package
cl_overloads<public> := class:
    Take<public>(X:int):int = X
    Take<public>(X:float):float = X
    Take<public>(X:cl_base):cl_base = X

# A member written with a qualifier
cl_qualified<public> := class:
    (cl_qualified:)Field<public>:int = 0

cl_struct<public> := struct:
    Left<public>:int = 0
    Right<public>:int = 0

cl_interface<public> := interface:
    Run<public>():int

cl_enum<public> := enum{One, Two, Three}

# Modules in modules
cl_outer<public> := module:
    ClOuterData<public>:int = 0
    cl_inner<public> := module:
        ClInnerData<public>:int = 0
        cl_inner_class<public> := class:
            Deep<public>:int = 0

# Overloads of a module over the types of the package
ClTake<public>(X:cl_struct):int = X.Left
ClTake<public>(X:cl_enum):int = 0
ClTake<public>(X:[]cl_sub):int = 0
