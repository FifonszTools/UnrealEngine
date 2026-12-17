// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <geo/MeshIO.h>
#include <carbon/io/Utils.h>
#include <carbon/utils/StringUtils.h>
#include <carbon/utils/Timer.h>

#include <filesystem>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

template <class T>
bool LoadMesh(const std::string& inputFilename, Mesh<T>& mesh, int readRetries)
{
    readRetries = std::max<int>(1, readRetries);
    bool readSuccess = false;
    if (!std::filesystem::exists(inputFilename))
    {
        LOG_ERROR("file \"{}\" does not exist", inputFilename);
        return false;
    }
    if (!std::filesystem::is_regular_file(inputFilename))
    {
        LOG_ERROR("file \"{}\" is not a regular file", inputFilename);
        return false;
    }
    if (TITAN_NAMESPACE::StringEndsWith(inputFilename, ".obj"))
    {
        while (!readSuccess && readRetries-- > 0)
        {
            // const std::string data = TITAN_NAMESPACE::ReadFile(inputFilename);
            // readSuccess = ObjFileReader<T>::readObjFromString(data, mesh);
            readSuccess = ObjFileReader<T>::readObj(inputFilename, mesh);
        }
    }
    else if (TITAN_NAMESPACE::StringEndsWith(inputFilename, ".drc"))
    {
        while (!readSuccess && readRetries-- > 0)
        {
            readSuccess = DracoFileReader<T>::readDraco(inputFilename, mesh);
        }
    }
    else if (TITAN_NAMESPACE::StringEndsWith(inputFilename, ".ply"))
    {
        while (!readSuccess && readRetries-- > 0)
        {
            readSuccess = PlyFileReader<T>::readPly(inputFilename, mesh);
        }
    }
    else
    {
        LOG_ERROR("unknown mesh type for input {}", inputFilename);
        return false;
    }
    if (!readSuccess)
    {
        LOG_ERROR("failed to read mesh \"{}\"", inputFilename);
        return false;
    }

    return readSuccess;
}

template <class T>
bool SaveMesh(const std::string& outputFilename, const Mesh<T>& mesh, int writeRetries, bool overwriteFiles, const typename DracoFileWriter<T>::Options& options, int readRetries, bool validateOutput)
{
    bool writeSuccess = false;
    Mesh<T> validationMesh;

    if (std::filesystem::is_directory(outputFilename))
    {
        LOG_ERROR("output \"{}\" is a directory", outputFilename);
        return false;
    }

    if (std::filesystem::exists(outputFilename))
    {
        if (overwriteFiles)
        {
            // first delete the target if it exists
            std::filesystem::remove(outputFilename);
        }
        else
        {
            LOG_ERROR("output \"{}\" already exist", outputFilename);
            return false;
        }
    }

    if (TITAN_NAMESPACE::StringEndsWith(outputFilename, ".obj"))
    {
        while (!writeSuccess && writeRetries-- > 0)
        {
            ObjFileWriter<T>::writeObj(mesh, outputFilename, options.withTexture);
            if (validateOutput) {
                writeSuccess = LoadMesh(outputFilename, validationMesh, readRetries);
            }
            else {
                writeSuccess = (std::filesystem::exists(std::filesystem::path(outputFilename)) && (std::filesystem::file_size(std::filesystem::path(outputFilename)) > 0)) ? true : false;
            }
        }
    }
    else if (TITAN_NAMESPACE::StringEndsWith(outputFilename, ".drc"))
    {
        if (mesh.NumQuads() > 0) {
            LOG_ERROR("draco compression only supports triangle meshes");
            return false;
        }
        while (!writeSuccess && writeRetries-- > 0)
        {
            if (DracoFileWriter<T>::writeDraco(mesh, outputFilename, options)) {
                if (validateOutput) {
                    writeSuccess = LoadMesh(outputFilename, validationMesh, readRetries);
                }
                else {
                    writeSuccess = (std::filesystem::exists(std::filesystem::path(outputFilename)) && (std::filesystem::file_size(std::filesystem::path(outputFilename)) > 0)) ? true : false;
                }

            }
        }
    }
    else if (TITAN_NAMESPACE::StringEndsWith(outputFilename, ".ply"))
    {
        LOG_ERROR("no ply writing support");
        return false;
    }
    else
    {
        LOG_ERROR("unknown mesh type for output {}", outputFilename);
        return false;
    }

    return writeSuccess;
}

template bool LoadMesh(const std::string& inputFilename, Mesh<float>& mesh, int readRetries);
template bool LoadMesh(const std::string& inputFilename, Mesh<double>& mesh, int readRetries);
template bool SaveMesh(const std::string& outputFilename, const Mesh<float>& mesh, int writeRetries, bool overwriteFiles, const typename DracoFileWriter<float>::Options& options, int readRetries, bool validateOutput);
template bool SaveMesh(const std::string& outputFilename, const Mesh<double>& mesh, int writeRetries, bool overwriteFiles, const typename DracoFileWriter<double>::Options& options, int readRetries, bool validateOutput);

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
