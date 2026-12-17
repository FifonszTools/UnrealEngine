// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <geo/Mesh.h>
#include <geo/DracoFileFormat.h>
#include <geo/ObjFileFormat.h>
#include <geo/PlyFileFormat.h>

#include <string>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

template <class T>
bool LoadMesh(const std::string& inputFilename, Mesh<T>& mesh, int readRetries = 1);

template <class T>
bool SaveMesh(const std::string& outputFilename, const Mesh<T>& mesh, int writeRetries, bool overwriteFiles, const typename DracoFileWriter<T>::Options& options, int readRetries = 1, bool validateOutput = false);


CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
