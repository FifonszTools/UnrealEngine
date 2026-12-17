// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

//! from irlcpp code

#include <geo/Math.h>

#include <string>
#include <stdio.h>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

template <class T>
class Mesh;


template <class T>
class PlyFileReader
{
public:
    static bool readPly(std::string fileName, Mesh<T>& mesh);
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
