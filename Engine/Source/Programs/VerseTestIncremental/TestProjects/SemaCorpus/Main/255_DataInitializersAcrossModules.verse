# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Data whose initializer reads data of another module, or a member default that reads data, written before and after it, and initializers of two modules that read each other

# Written before it
rdi_a3o := module:
    rdi_Y:int = 1
    rdi_X:int = rdi_Y

# A member default reads module data written after the class
rdi_a9 := module:
    rdi_c := class{rdi_A:int = rdi_Y}
    rdi_Y:int = 1

# Written before the class
rdi_a9o := module:
    rdi_Y:int = 1
    rdi_c := class{rdi_A:int = rdi_Y}

# Data of a module inside reads data of the module around it written after
rdi_a10 := module:
    rdi_M := module{rdi_X<public>:int = rdi_Y}
    rdi_Y:int = 1

# Written before
rdi_a10o := module:
    rdi_Y:int = 1
    rdi_M := module{rdi_X<public>:int = rdi_Y}

# Data reads data of a module inside written after
rdi_a11 := module:
    rdi_X:int = rdi_M.rdi_Y
    rdi_M := module{rdi_Y<public>:int = 1}

# Written before
rdi_a11o := module:
    rdi_M := module{rdi_Y<public>:int = 1}
    rdi_X:int = rdi_M.rdi_Y

# Module data reads a member default of a class written after, that reads data written last
rdi_a13 := module:
    rdi_X:int = rdi_c{}.rdi_A
    rdi_c := class<computes>{rdi_A:int = rdi_Y}
    rdi_Y:int = 1

# Reversed
rdi_a13o := module:
    rdi_Y:int = 1
    rdi_c := class<computes>{rdi_A:int = rdi_Y}
    rdi_X:int = rdi_c{}.rdi_A

# Data of two modules whose initializers read each other
rdi_r1 := module:
    rdi_M1 := module{rdi_X<public>:int = rdi_M2.rdi_Y}
    rdi_M2 := module{rdi_Y<public>:int = rdi_M1.rdi_X}

# Other order
rdi_r1o := module:
    rdi_M2 := module{rdi_Y<public>:int = rdi_M1.rdi_X}
    rdi_M1 := module{rdi_X<public>:int = rdi_M2.rdi_Y}

# Data and data of a module inside whose initializers read each other
rdi_r2 := module:
    rdi_X:int = rdi_M.rdi_Y
    rdi_M := module{rdi_Y<public>:int = rdi_X}

# Other order
rdi_r2o := module:
    rdi_M := module{rdi_Y<public>:int = rdi_X}
    rdi_X:int = rdi_M.rdi_Y

# Data whose initializer reads a member default that reads the data
rdi_r5 := module:
    rdi_c := class<computes>{rdi_A:int = rdi_Y}
    rdi_Y:int = rdi_c{}.rdi_A

# Other order
rdi_r5o := module:
    rdi_Y:int = rdi_c{}.rdi_A
    rdi_c := class<computes>{rdi_A:int = rdi_Y}

# Data of three modules in a ring
rdi_r8 := module:
    rdi_M1 := module{rdi_X<public>:int = rdi_M2.rdi_Y}
    rdi_M2 := module{rdi_Y<public>:int = rdi_M3.rdi_Z}
    rdi_M3 := module{rdi_Z<public>:int = rdi_M1.rdi_X}

# Other order
rdi_r8o := module:
    rdi_M3 := module{rdi_Z<public>:int = rdi_M1.rdi_X}
    rdi_M2 := module{rdi_Y<public>:int = rdi_M3.rdi_Z}
    rdi_M1 := module{rdi_X<public>:int = rdi_M2.rdi_Y}
