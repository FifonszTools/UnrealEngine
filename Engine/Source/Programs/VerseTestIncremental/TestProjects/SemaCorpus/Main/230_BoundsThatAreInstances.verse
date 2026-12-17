# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Explicit type parameters bounded by an instance of a parametric type, and arguments that inherit the instance, in more than one order.

# The bound is an instance of a second parametric class over a class, the argument a class that inherits the instance
rib_n1 := module:
    ibq(t:type) := class{}
    ibp(t:subtype(ibq(ibc))) := class{}
    ibc := class{IbX:?ibp(ibe) = false}
    ibe := class(ibq(ibc)){}

# The other order
rib_n1o := module:
    ibe := class(ibq(ibc)){}
    ibc := class{IbX:?ibp(ibe) = false}
    ibp(t:subtype(ibq(ibc))) := class{}
    ibq(t:type) := class{}

# The bound is an instance of an interface over the class that implements it and holds the instance
rib_n2 := module:
    ibj(t:type) := interface{}
    ibp(t:subtype(ibj(ibc))) := class{}
    ibc := class(ibj(ibc)){IbX:?ibp(ibc) = false}

# The other order
rib_n2o := module:
    ibc := class(ibj(ibc)){IbX:?ibp(ibc) = false}
    ibp(t:subtype(ibj(ibc))) := class{}
    ibj(t:type) := interface{}

# The argument inherits another instance
rib_n3 := module:
    ibq(t:type) := class{}
    ibp(t:subtype(ibq(int))) := class{}
    ibe := class(ibq(float)){}
    IbX:?ibp(ibe) = false

# The other order
rib_n3o := module:
    IbX:?ibp(ibe) = false
    ibe := class(ibq(float)){}
    ibp(t:subtype(ibq(int))) := class{}
    ibq(t:type) := class{}

# The argument inherits the instance of the bound, over int
rib_n4 := module:
    ibq(t:type) := class{}
    ibp(t:subtype(ibq(int))) := class{}
    ibe := class(ibq(int)){}
    IbX:?ibp(ibe) = false

# The other order
rib_n4o := module:
    IbX:?ibp(ibe) = false
    ibe := class(ibq(int)){}
    ibp(t:subtype(ibq(int))) := class{}
    ibq(t:type) := class{}

# The argument implements the instance through its base
rib_n5 := module:
    ibj(t:type) := interface{}
    ibc := class{}
    ibb := class(ibj(ibc)){}
    ibd := class(ibb){}
    ibp(t:subtype(ibj(ibc))) := class{}
    IbX:?ibp(ibd) = false

# The other order
rib_n5o := module:
    IbX:?ibp(ibd) = false
    ibp(t:subtype(ibj(ibc))) := class{}
    ibd := class(ibb){}
    ibb := class(ibj(ibc)){}
    ibc := class{}
    ibj(t:type) := interface{}

# A function with an explicit type parameter bounded by an instance, called
rib_n6 := module:
    ibq(t:type) := class{}
    ibc := class{}
    ibe := class(ibq(ibc)){}
    IbF(t:subtype(ibq(ibc)), IbX:t):void = {}
    IbCall():void = { IbF(ibe, ibe{}) }

# The other order
rib_n6o := module:
    IbCall():void = { IbF(ibe, ibe{}) }
    IbF(t:subtype(ibq(ibc)), IbX:t):void = {}
    ibe := class(ibq(ibc)){}
    ibc := class{}
    ibq(t:type) := class{}

# The bound is an instance over an instance
rib_n7 := module:
    ibq(t:type) := class{}
    ibc := class{}
    ibp(t:subtype(ibq(ibq(ibc)))) := class{}
    ibe := class(ibq(ibq(ibc))){}
    IbX:?ibp(ibe) = false

# The other order
rib_n7o := module:
    IbX:?ibp(ibe) = false
    ibe := class(ibq(ibq(ibc))){}
    ibp(t:subtype(ibq(ibq(ibc)))) := class{}
    ibc := class{}
    ibq(t:type) := class{}
