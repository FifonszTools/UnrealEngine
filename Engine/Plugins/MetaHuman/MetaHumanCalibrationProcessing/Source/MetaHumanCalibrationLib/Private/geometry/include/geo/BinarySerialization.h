// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Math.h>
#include <geo/Mesh.h>

#include <limits>
#include <stdio.h>
#include <string>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo::io)

template <class T>
bool ToBinaryFile(FILE* pFile, const Eigen::SparseMatrix<T>& mat) {
    // The on-disk format stores extents and indices as 32-bit, while Eigen::Index is 64-bit, so
    // every one of these is a narrowing conversion. Spell the casts out (MSVC builds /W4 /WX and
    // rejects the implicit ones) and refuse outright rather than silently writing a truncated
    // index for a matrix too large to represent -- that would produce a file that loads without
    // complaint and is wrong.
    constexpr Eigen::Index kMaxIndex = static_cast<Eigen::Index>(std::numeric_limits<int>::max());
    if ((mat.rows() > kMaxIndex) || (mat.cols() > kMaxIndex) || (mat.nonZeros() > kMaxIndex)) {
        return false;
    }

    const int rows = static_cast<int>(mat.rows());
    const int cols = static_cast<int>(mat.cols());
    const int nnz  = static_cast<int>(mat.nonZeros());

    bool success = true;

    success &= (fwrite(&rows, sizeof(int), 1, pFile) == 1);
    success &= (fwrite(&cols, sizeof(int), 1, pFile) == 1);
    success &= (fwrite(&nnz,  sizeof(int), 1, pFile) == 1);

    for (Eigen::Index k = 0; k < mat.outerSize(); ++k) {
        for (typename Eigen::SparseMatrix<T>::InnerIterator it(mat, k); it; ++it) {
            const int row = static_cast<int>(it.row());
            const int col = static_cast<int>(it.col());
            const T value = it.value();
            success &= (fwrite(&row, sizeof(int), 1, pFile) == 1);
            success &= (fwrite(&col, sizeof(int), 1, pFile) == 1);
            success &= (fwrite(&value, sizeof(T), 1, pFile) == 1);
        }
    }

    return success;
}

template <typename T>
inline bool ToBinaryFile(FILE* pFile, const T& value, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0)
{
    return (fwrite(&value, sizeof(T), 1, pFile) == 1);
}

template <typename T>
inline bool ToBinaryFile(FILE* pFile, const T& str, typename std::enable_if<std::is_same<T, std::string>::value, int>::type = 0)
{
    bool success = true;
    success &= ToBinaryFile<uint32_t>(pFile, (uint32_t)str.size());
    success &= (fwrite(str.data(), 1, str.size(), pFile) == str.size());
    return success;
}

//! Serializes a column-major matrix to binary format
template <class T, int R, int C>
bool ToBinaryFile(FILE* pFile, const Eigen::Matrix<T, R, C>& mat)
{
    bool success = true;
    int r = static_cast<int>(mat.rows());
    int c = static_cast<int>(mat.cols());
    success &= (fwrite(&r, sizeof(r), 1, pFile) == 1);
    success &= (fwrite(&c, sizeof(c), 1, pFile) == 1);
    if (mat.size() > 0)
    {
        success &= (fwrite(mat.data(), sizeof(T) * r * c, 1, pFile) == 1);
    }
    return success;
}

template <typename S, typename T>
inline bool ToBinaryFile(FILE* pFile, const std::map<S,T>& values);

template <typename T>
bool ToBinaryFile(FILE* pFile, const Mesh<T>& mesh);

template <typename T>
bool FromBinaryFile(FILE* pFile, Mesh<T>& mesh);

template <class T>
inline bool ToBinaryFile(FILE* pFile, const std::shared_ptr<const Mesh<T>>& mesh);

template <class T>
inline bool FromBinaryFile(FILE* pFile, std::shared_ptr<Mesh<T>>& mesh);

template <typename T>
inline bool ToBinaryFile(FILE* pFile, const std::vector<T>& values, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0)
{
    if (!ToBinaryFile<uint64_t>(pFile, (uint64_t)values.size())) return false;
    size_t itemsWritten= fwrite(values.data(), sizeof(T), values.size(), pFile);
    return (itemsWritten == values.size());
}

template <typename T>
bool ToBinaryFile(FILE* pFile, const std::vector<T>& values, typename std::enable_if<!std::is_arithmetic<T>::value, int>::type = 0)
{
    if (!ToBinaryFile<uint64_t>(pFile, (uint64_t)values.size())) return false;
    for (size_t i = 0;  i < values.size(); ++i)
    {
        if (!ToBinaryFile(pFile, values[i])) return false;
    }
    return true;
}

template <typename S, typename T>
inline bool ToBinaryFile(FILE* pFile, const std::map<S,T>& values)
{
    if (!ToBinaryFile<uint32_t>(pFile, (uint32_t)values.size())) return false;
    for (const auto& [key, value] : values)
    {
        if (!ToBinaryFile(pFile, key)) return false;
        if (!ToBinaryFile(pFile, value)) return false;
    }
    return true;
}


template <typename S, typename T>
inline bool ToBinaryFile(FILE* pFile, const std::pair<S, T>& pair)
{
    if (!ToBinaryFile(pFile, pair.first))
        return false;
    if (!ToBinaryFile(pFile, pair.second))
        return false;

    return true;
}


template <typename T>
inline bool FromBinaryFile(FILE* pFile, T& value, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0)
{
    return (fread(&value, sizeof(T), 1, pFile) == 1);
}

template <typename T>
bool FromBinaryFile(FILE* pFile, T& str, typename std::enable_if<std::is_same<T, std::string>::value, int>::type = 0)
{
    uint32_t size = 0;
    if (!FromBinaryFile<uint32_t>(pFile, size)) return false;
    str.resize(size);
    return (fread(str.data(), 1, size, pFile) == (size_t)size);
}

template <class T>
bool FromBinaryFile(FILE* pFile, Eigen::SparseMatrix<T>& mat) {
    int rows, cols, nnz;

    if (fread(&rows, sizeof(int), 1, pFile) != 1)
    {
        return false;
    }
    if (fread(&cols, sizeof(int), 1, pFile) != 1)
    {
        return false;
    }
    if (fread(&nnz, sizeof(int), 1, pFile) != 1)
    {
        return false;
    }

    std::vector<Eigen::Triplet<T>> triplets;
    triplets.reserve(nnz);

    for (int i = 0; i < nnz; ++i) {
        int row, col;
        T value;

        if (fread(&row, sizeof(int), 1, pFile) != 1)
        {
            return false;
        }
        if (fread(&col, sizeof(int), 1, pFile) != 1)
        {
            return false;
        }

        if (fread(&value, sizeof(T), 1, pFile) != 1)
        {
            return false;
        }

        triplets.emplace_back(row, col, value);
    }

    mat.resize(rows, cols);
    mat.setFromTriplets(triplets.begin(), triplets.end());
    return true;
}

//! Deserializes a column-major matrix from binary format
template <class T, int R, int C>
bool FromBinaryFile(FILE* pFile, Eigen::Matrix<T, R, C>& mat)
{
    int r = 0;
    int c = 0;

    if (fread(&r, sizeof(r), 1, pFile) != 1)
    {
        return false;
    }
    if (fread(&c, sizeof(c), 1, pFile) != 1)
    {
        return false;
    }

    if constexpr (R >= 0)
    {
        if (r != R) { return false; }
    }
    if constexpr (C >= 0)
    {
        if (c != C) { return false; }
    }
    mat.resize(r, c);
    if (mat.size() > 0)
    {
        if (fread(mat.data(), sizeof(T) * r * c, 1, pFile) != 1)
        {
            return false;
        }
    }
    return true;
}

template <typename S, typename T>
inline bool FromBinaryFile(FILE* pFile, std::map<S,T>& values);

template <typename T>
inline bool FromBinaryFile(FILE* pFile, std::vector<T>& values, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0)
{
    uint64_t size{};
    if (!FromBinaryFile<uint64_t>(pFile, size)) return false;
    values.resize(size);
    return (fread(values.data(), sizeof(T), values.size(), pFile) == values.size());
}

template <typename T>
bool FromBinaryFile(FILE* pFile, std::vector<T>& values, typename std::enable_if<!std::is_arithmetic<T>::value, int>::type = 0)
{
    uint64_t size{};
    if (!FromBinaryFile<uint64_t>(pFile, size)) return false;
    values.resize(size);
    for (size_t i = 0;  i < values.size(); ++i)
    {
        if (!FromBinaryFile(pFile, values[i])) return false;
    }
    return true;
}

template <typename S, typename T>
inline bool FromBinaryFile(FILE* pFile, std::map<S,T>& values)
{
    values.clear();
    uint32_t size;
    if (!FromBinaryFile<uint32_t>(pFile, size)) return false;
    for (uint32_t i = 0; i < size; ++i)
    {
        S key;
        T value;
        if (!FromBinaryFile(pFile, key)) return false;
        if (!FromBinaryFile(pFile, value)) return false;
        values.emplace(std::make_pair(std::move(key), std::move(value)));
    }
    return true;
}

template <typename S, typename T>
inline bool FromBinaryFile(FILE* pFile, std::pair<S, T>& pair)
{
    S key;
    T value;
    if (!FromBinaryFile(pFile, key))
        return false;
    if (!FromBinaryFile(pFile, value))
        return false;

    pair = std::make_pair(std::move(key), std::move(value));
    return true;
}


//! utility to read and check for a value, and revert in case the value is not valid
template <typename T>
inline bool ReadAndCheckOrRevertFromBinaryFile(FILE* pFile, const T& expected)
{
    T value{};
    size_t itemsRead = fread(&value, sizeof(T), 1, pFile);
    if (itemsRead != 1)
    {
        return false;
    }
    if (value != expected)
    {
        fseek(pFile, -(int)sizeof(T), SEEK_CUR);
        return false;
    }
    return true;
}


template <typename T>
bool ToBinaryFile(FILE* pFile, const Mesh<T>& mesh)
{
    bool success = true;
    success &= io::ToBinaryFile(pFile, mesh.m_version);
    success &= io::ToBinaryFile(pFile, mesh.m_vertices);
    success &= io::ToBinaryFile(pFile, mesh.m_tris);
    success &= io::ToBinaryFile(pFile, mesh.m_quads);
    success &= io::ToBinaryFile(pFile, mesh.m_normals);
    success &= io::ToBinaryFile(pFile, mesh.m_texcoords);
    success &= io::ToBinaryFile(pFile, mesh.m_tex_tris);
    success &= io::ToBinaryFile(pFile, mesh.m_tex_quads);
    return success;
}

template <typename T>
bool FromBinaryFile(FILE* pFile, Mesh<T>& mesh)
{
    bool success = true;
    int32_t version;
    success &= io::FromBinaryFile(pFile, version);
    if (success && version == 1)
    {
        success &= io::FromBinaryFile(pFile, mesh.m_vertices);
        success &= io::FromBinaryFile(pFile, mesh.m_tris);
        success &= io::FromBinaryFile(pFile, mesh.m_quads);
        success &= io::FromBinaryFile(pFile, mesh.m_normals);
        success &= io::FromBinaryFile(pFile, mesh.m_texcoords);
        success &= io::FromBinaryFile(pFile, mesh.m_tex_tris);
        success &= io::FromBinaryFile(pFile, mesh.m_tex_quads);
    }
    else
    {
        success = false;
    }
    return success;
}


// template specializations for serializing and deserializing shared ptrs to meshes
template <class T>
inline bool ToBinaryFile(FILE* pFile, const std::shared_ptr<const Mesh<T>>& mesh)
{
    bool bInitialized = mesh.get() != nullptr;
    if (!io::ToBinaryFile(pFile, bInitialized))
        return false;

    if (bInitialized)
    {
        if (!io::ToBinaryFile(pFile, *mesh))
            return false;
    }

    return true;
}


template <class T>
inline bool FromBinaryFile(FILE* pFile, std::shared_ptr<Mesh<T>>& mesh)
{
    bool bInitialized;
    if (!io::FromBinaryFile(pFile, bInitialized))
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
        if (!io::FromBinaryFile(pFile, *mesh.get()))
        {
            return false;
        }
    }

    return true;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo::io)

// The nls copy of this header was removed; these keep the TITAN_NAMESPACE::io names working. The trio::BoundedIOStream
// readers are in nls/serialization/TrioBinarySerialization.h (the geometry module does not depend on TRiO).
CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::io)

using geo::io::ToBinaryFile;
using geo::io::FromBinaryFile;
using geo::io::ReadAndCheckOrRevertFromBinaryFile;

CARBON_NAMESPACE_END(TITAN_NAMESPACE::io)
