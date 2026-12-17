// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The trio::BoundedIOStream readers of the binary serialization. The FILE* readers / writers and the types they read are in the
// geometry module (geo/BinarySerialization.h), which does not depend on TRiO; these are declared in the same namespaces
// (geo::io, and geo for Affine), so that argument dependent lookup finds them. The mesh reader uses Mesh's public setters only.

#include <geo/AffineSerialization.h>
#include <geo/BinarySerialization.h>
#include <geo/Mesh.h>

#include <trio/Stream.h>
#include <terse/archives/binary/InputArchive.h>
#include <terse/archives/binary/OutputArchive.h>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo::io)

/** Serialiazation methods that should eventually replace the FILE* operations */

template <typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, T& value, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0);

template <typename T>
bool FromBinaryFile(trio::BoundedIOStream* stream, T& str, typename std::enable_if<std::is_same<T, std::string>::value, int>::type = 0);

template <class T>
bool FromBinaryFile(trio::BoundedIOStream* stream, Eigen::SparseMatrix<T>& mat);

template <class T, int R, int C>
bool FromBinaryFile(trio::BoundedIOStream* stream, Eigen::Matrix<T, R, C>& mat);

template <typename S, typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::map<S, T>& values);

template <typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::vector<T>& values, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0);

template <typename T>
bool FromBinaryFile(trio::BoundedIOStream* stream, std::vector<T>& values, typename std::enable_if<!std::is_arithmetic<T>::value, int>::type = 0);

template <typename S, typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::pair<S, T>& pair);

template <typename T>
bool FromBinaryFile(trio::BoundedIOStream* stream, Mesh<T>& mesh);

template <class T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::shared_ptr<Mesh<T>>& mesh);

template <typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, T& value, typename std::enable_if<std::is_arithmetic<T>::value, int>::type)
{
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&value), sizeof(T)));
    return (bytesRead == sizeof(T));
}

template <typename T>
bool FromBinaryFile(trio::BoundedIOStream* stream, T& str, typename std::enable_if<std::is_same<T, std::string>::value, int>::type)
{
    uint32_t size = 0;
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&size), sizeof(uint32_t)));
    if (bytesRead != sizeof(uint32_t))
    {
        return false;
    }

    // Check if we have enough data remaining in the stream
    std::uint64_t currentPos = stream->tell();
    std::uint64_t streamSize = stream->size();
    if (currentPos + size > streamSize)
    {
        return false;
    }
    str.resize(size);
    if (size > 0)
    {
        bytesRead = bytesOf(stream->read(const_cast<char*>(str.data()), size));
        if (bytesRead != size)
        {
            return false;
        }
    }

    return true;

}

template <class T>
bool FromBinaryFile(trio::BoundedIOStream* stream, Eigen::SparseMatrix<T>& mat)
{
    if (!stream)
    {
        return false;
    }

    int rows, cols, nnz;
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&rows), sizeof(int)));
    if (bytesRead != sizeof(int)) return false;
    bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&cols), sizeof(int)));
    if (bytesRead != sizeof(int)) return false;
    bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&nnz), sizeof(int)));
    if (bytesRead != sizeof(int)) return false;
    
    std::vector<Eigen::Triplet<T>> triplets;
    triplets.reserve(nnz);
    
    for (int i = 0; i < nnz; ++i)
    {
        int row, col;
        T value;
        bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&row), sizeof(int)));
        if (bytesRead != sizeof(int)) return false;
        bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&col), sizeof(int)));
        if (bytesRead != sizeof(int)) return false;
        bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&value), sizeof(T)));
        if (bytesRead != sizeof(T)) return false;
        triplets.emplace_back(row, col, value);
    }
    
    mat.resize(rows, cols);
    mat.setFromTriplets(triplets.begin(), triplets.end());
    return true;
}

template <class T, int R, int C>
bool FromBinaryFile(trio::BoundedIOStream* stream, Eigen::Matrix<T, R, C>& mat)
{
    if (!stream)
    {
        return false;
    }

    int r = 0;
    int c = 0;
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&r), sizeof(int)));
    if (bytesRead != sizeof(int))
    {
        return false;
    }

    bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&c), sizeof(int)));
    if (bytesRead != sizeof(int))
    {
        return false;
    }

    if constexpr (R >= 0)
    {
        if (r != R)
        {
            return false;
        }
    }
    if constexpr (C >= 0)
    {
        if (c != C)
        {
            return false;
        }
    }

    mat.resize(r, c);
    if (mat.size() > 0)
    {
        bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(mat.data()), sizeof(T) * r * c));
        if (bytesRead != sizeof(T) * r * c)
            return false;
    }
    return true;

}

template <typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::vector<T>& values, typename std::enable_if<std::is_arithmetic<T>::value, int>::type)
{
    if (!stream)
    {
        return false;
    }

    uint64_t size {};
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&size), sizeof(uint64_t)));
    if (bytesRead != sizeof(uint64_t))
    {
        return false;
    }

    values.resize(size);
    if (size > 0)
    {
        bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(values.data()), sizeof(T) * size));
        if (bytesRead != sizeof(T) * size)
        {
            return false;
        }
    }
    return true;
}

template <typename T>
bool FromBinaryFile(trio::BoundedIOStream* stream, std::vector<T>& values, typename std::enable_if<!std::is_arithmetic<T>::value, int>::type)
{
    if (!stream)
    {
        return false;
    }

    uint64_t size {};
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&size), sizeof(uint64_t)));
    if (bytesRead != sizeof(uint64_t))
    {
        return false;
    }

    values.resize(size);
    for (size_t i = 0; i < values.size(); ++i)
    {
        if (!FromBinaryFile(stream, values[i]))
        {
            return false;
        }
    }
    return true;
}

template <typename S, typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::map<S, T>& values)
{
    if (!stream)
    {
        return false;
    }

    values.clear();
    uint32_t size;
    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&size), sizeof(uint32_t)));
    if (bytesRead != sizeof(uint32_t))
    {
        return false;
    }

    for (uint32_t i = 0; i < size; ++i)
    {
        S key;
        T value;
        if (!FromBinaryFile(stream, key))
        {
            return false;
        }
        if (!FromBinaryFile(stream, value))
        {
            return false;
        }
        values.emplace(std::make_pair(std::move(key), std::move(value)));
    }
    return true;

}

template <typename S, typename T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::pair<S, T>& pair)
{
    if (!stream)
    {
        return false;
    }

    S key;
    T value;
    if (!FromBinaryFile(stream, key))
    {
        return false;
    }
    if (!FromBinaryFile(stream, value))
    {
        return false;
    }

    pair = std::make_pair(std::move(key), std::move(value));
    return true;
}

template <typename T>
bool FromBinaryFile(trio::BoundedIOStream* stream, Mesh<T>& mesh)
{
    if (!stream)
    {
        return false;
    }

    bool success = true;
    int32_t version = -1;

    success &= io::FromBinaryFile(stream, version);
    if (success && version == 1)
    {
        Eigen::Matrix<T, 3, -1> vertices;
        Eigen::Matrix<int, 3, -1> tris;
        Eigen::Matrix<int, 4, -1> quads;
        Eigen::Matrix<T, 3, -1> normals;
        Eigen::Matrix<T, 2, -1> texcoords;
        Eigen::Matrix<int, 3, -1> texTris;
        Eigen::Matrix<int, 4, -1> texQuads;
        success &= FromBinaryFile(stream, vertices);
        success &= FromBinaryFile(stream, tris);
        success &= FromBinaryFile(stream, quads);
        success &= FromBinaryFile(stream, normals);
        success &= FromBinaryFile(stream, texcoords);
        success &= FromBinaryFile(stream, texTris);
        success &= FromBinaryFile(stream, texQuads);
        if (success)
        {
            // the geometry setters clear the vertex normals, so these are set last
            mesh.SetVertices(std::move(vertices));
            mesh.SetTriangles(std::move(tris));
            mesh.SetQuads(std::move(quads));
            mesh.SetTexcoords(std::move(texcoords));
            mesh.SetTexTriangles(std::move(texTris));
            mesh.SetTexQuads(std::move(texQuads));
            mesh.SetVertexNormals(std::move(normals));
        }
    }
    return success;
}

template <class T>
inline bool FromBinaryFile(trio::BoundedIOStream* stream, std::shared_ptr<Mesh<T>>& mesh)
{
    if (!stream)
    {
        return false;
    }

    bool bInitialized;
    if (!FromBinaryFile(stream, bInitialized))
    {
        return false;
    }

    if (!bInitialized)
    {
        mesh = nullptr;
    }
    else
    {
        mesh = std::make_shared<Mesh<T>>();
        if (!FromBinaryFile(stream, *mesh.get()))
        {
            return false;
        }
    }

    return true;
}

template <typename T>
inline bool ReadAndCheckOrRevertFromBoundedIOStream(trio::BoundedIOStream* stream, const T& expected)
{
    if (!stream)
    {
        return false;
    }

    std::size_t currentPos = stream->tell();
    T value {};

    std::size_t bytesRead = bytesOf(stream->read(reinterpret_cast<char*>(&value), sizeof(T)));
    if (bytesRead != sizeof(T))
    {
        stream->seek(currentPos);
        return false;
    }

    if (value != expected)
    {
        stream->seek(currentPos);
        return false;
    }
    return true;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo::io)

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

//! Deserializes an affine matrix from binary format
template <class T, int R, int C>
bool FromBinaryFile(trio::BoundedIOStream* stream, Affine<T, R, C>& mat)
{
    bool success = true;
    Eigen::Vector<T, R> trans;
    Eigen::Matrix<T, R, C> linear;

    success &= io::FromBinaryFile(stream, trans);
    success &= io::FromBinaryFile(stream, linear);

    if (success == true)
    {
        mat.SetTranslation(trans);
        mat.SetLinear(linear);
    }

    return success;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)

// TITAN_NAMESPACE names (as with the nls copy of BinarySerialization.h): a using-declaration only takes the overloads declared
// before it, so the trio ones are named again here.
CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::io)

using geo::io::FromBinaryFile;
using geo::io::ReadAndCheckOrRevertFromBoundedIOStream;

CARBON_NAMESPACE_END(TITAN_NAMESPACE::io)

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

using geo::FromBinaryFile;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
