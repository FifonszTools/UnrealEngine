# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Unique and persistable types that name themselves or each other in a member.

# A unique class with a map keyed by itself
rcp_c6 := module:
    c := class<unique>{M:[c]int = map{}}

# A unique class with a map keyed by its derived class
rcp_c7 := module:
    c := class<unique>{M:[d]int = map{}}
    d := class(c){}

# The derived class first
rcp_c7o := module:
    d := class(c){}
    c := class<unique>{M:[d]int = map{}}

# A persistable class that holds an option of itself
rcp_c17 := module:
    c := class<final><persistable>{X:?c = false}

# A persistable class and struct that hold each other
rcp_c18 := module:
    c := class<final><persistable>{X:?s = false}
    s := struct<persistable>{Y:?c = false}

# The other order
rcp_c18o := module:
    s := struct<persistable>{Y:?c = false}
    c := class<final><persistable>{X:?s = false}
