# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The access levels of the members of a class, a struct and an interface and of enumerators, the specifiers of members, and names that a member which is not accessible has too. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Each level in a class. A specifier of a data member is looked up from the scope the class is in; a specifier of a method that names a built-in level is taken by its name.
zma_levels := class:
    ZmaPublic<public>:int = 0
    ZmaProtected<protected>:int = 0
    ZmaInternal<internal>:int = 0
    ZmaPrivate<private>:int = 0
    ZmaDefault:int = 0
    ZmaScoped<scoped{ZmaBase}>:int = 0
    ZmaNamed<zma_named_level>:int = 0
    ZmaFinal<public><final>:int = 0
    var ZmaVar<protected>:int = 0
    ZmaPublicMethod<public>():void = {}
    ZmaProtectedMethod<protected>():void = {}
    ZmaInternalMethod<internal>():void = {}
    ZmaPrivateMethod<private>():void = {}
    ZmaDefaultMethod():void = {}
    ZmaScopedMethod<scoped{ZmaBase}>():void = {}

# A scoped level that is defined after the class whose data member names it
zma_named_level := scoped{ZmaBase}

# In an interface
zma_interface := interface:
    ZmaIPublic<public>():void
    ZmaIProtected<protected>():void
    ZmaIPrivate<private>():void = {}
    ZmaIDefault():void
    ZmaIData<public>:int
    ZmaIDataDefault:int

# In a struct a field is public
zma_struct := struct:
    ZmaSPublic<public>:int = 0
    ZmaSDefault:int = 0

# Enumerators are public
zma_enum := enum{ZmaOne, ZmaTwo}
zma_enum_internal<internal> := enum:
    ZmaThree

# The class of a parametric type
zma_param(t:type) := class:
    ZmaPValue<public>:t
    ZmaPHidden<private>:?t = false
    ZmaPMethod<protected>(X:t):t = X

ZmaBase<public> := module:
    zma_base<public> := class:
        zma_internal_method():void = {}
        zma_private_method<private>():void = {}
        zma_internal_data:int = 0
        zma_private_data<private>:int = 0
        zma_level:int = 0

    # A class that is internal to the module: its members are not accessible where it is not, whatever their level
    zma_hidden := class:
        zma_of_hidden<public>():void = {}
        zma_data_of_hidden<public>:int = 0
    zma_shown<public> := class(zma_hidden){}

    zma_pbase<public>(t:type) := class:
        zma_protected_of_param<protected>():void = {}

    zma_ibase<public> := interface:
        zma_internal_of_interface():void

    # A module inside that of the base class: what is internal to ZmaBase is accessible here, what is private to the class is not
    ZmaInner<public> := module:
        zma_private_method := class{}
        zma_inner := class(zma_base):
            ZmaInnerUse:?zma_private_method = false
            ZmaInnerMethod(X:zma_private_method):?zma_private_method = false

# A module beside that of the base class. Each name is a class of this module and an inherited member that is not accessible from here: the member is dropped, and the name means the class.
ZmaUse<public> := module:
    using { ZmaBase }
    zma_internal_method := class{}
    zma_private_method := class{}
    zma_internal_data := class{}
    zma_private_data := class{}
    zma_of_hidden := class{}
    zma_data_of_hidden := class{}
    zma_protected_of_param := class{}
    zma_internal_of_interface := class{}
    zma_level := scoped{ZmaUse}

    # Internal and private members of a class of another module
    zma_sub := class(zma_base):
        ZmaUseInternalMethod:?zma_internal_method = false
        ZmaUsePrivateMethod:?zma_private_method = false
        ZmaUseInternalData:?zma_internal_data = false
        ZmaUsePrivateData:?zma_private_data = false
        ZmaUseMethod(X:zma_internal_method, Y:zma_private_data):?zma_private_method = false

        # A specifier that names a scoped level sets the level only where the class's scope has that one definition of the name. The class inherits a member of this name, so the member is internal. The name itself is looked up from the scope the class is in.
        ZmaAttributed<zma_level>:int = 0

    # Public members of a class that is not accessible, inherited through one that is
    zma_sub_shown := class(zma_shown):
        ZmaUseOfHidden:?zma_of_hidden = false
        ZmaUseDataOfHidden:?zma_data_of_hidden = false

    # A protected member of the class of a parametric type is not accessible from a class that inherits from an instance of it
    zma_sub_param := class(zma_pbase(int)):
        ZmaUseProtectedOfParam:?zma_protected_of_param = false

    # An internal member of an interface of another module
    zma_sub_interface := interface(zma_ibase):
        ZmaUseInternalOfInterface:?zma_internal_of_interface
