// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <geo/Math.h>

#include <string>
#include <stdio.h>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

template <class T>
class Mesh;


template <class T>
class DracoFileReader
{
public:
    static bool readDraco(std::string fileName, Mesh<T>& mesh);
};


template <class T>
class DracoFileWriter
{
public:
    struct Options {
        bool withTexture = false;
        // compression level (10 = smallest, 0 = largest, but fast)
        int compressionLevel = 10;
        int positionQuantization = 24;
        int texcoordQuantization = 24;
    };

    static bool writeDraco(const Mesh<T>& mesh, const std::string& filename, const Options& options);
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
