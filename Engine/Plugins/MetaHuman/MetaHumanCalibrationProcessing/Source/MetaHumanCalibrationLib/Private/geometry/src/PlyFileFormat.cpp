// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <geo/PlyFileFormat.h>
#include <geo/Mesh.h>
#include <carbon/io/Utils.h>

#if defined(CARBON_ENABLE_MINIPLY)
    #include <miniply.h>
#endif

#include <numeric>
#include <stdlib.h>
#include <string.h>
#include <vector>

#if defined(__clang__)
    #pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
__pragma(warning(disable:4996)) // fopen deprecation warning, use secure fopen_s
#endif


CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

#if defined(CARBON_ENABLE_MINIPLY)

template <class T>
constexpr miniply::PLYPropertyType MiniplyScalarFormat();
template <>
constexpr miniply::PLYPropertyType MiniplyScalarFormat<float>() { return miniply::PLYPropertyType::Float; }
template <>
constexpr miniply::PLYPropertyType MiniplyScalarFormat<double>() { return miniply::PLYPropertyType::Double; }

template <class T>
bool PlyFileReader<T>::readPly(std::string filename, Mesh<T>& mesh)
{
    // read file
    miniply::PLYReader reader(filename.c_str());

    // check for errors
    if (!reader.valid())
    {
        LOG_ERROR("error reading file {}: {}", filename, "Failed to load file");
        return false;
    }

    // merge all the parsed data
    Mesh<T> newMesh;

    // go over the ply ile and read all the stuff that's needed
    uint32_t indexes[3];
    while (reader.has_element())
    {
        if (reader.element_is(miniply::kPLYVertexElement) && reader.load_element())
        {
            if (reader.find_pos(indexes))
            {
                Eigen::Matrix<T, 3, -1> vertices(3, reader.num_rows());
                reader.extract_properties(indexes, 3, MiniplyScalarFormat<T>(), vertices.data());
                newMesh.SetVertices(vertices);
            }
            if (reader.find_texcoord(indexes))
            {
                Eigen::Matrix<T, 2, -1> texcoords(2, reader.num_rows());
                reader.extract_properties(indexes, 2, MiniplyScalarFormat<T>(), texcoords.data());
                texcoords.row(1) = Eigen::RowVectorX<T>::Ones(texcoords.cols()) - texcoords.row(1);
                newMesh.SetTexcoords(texcoords);
            }
        }
        else if (reader.element_is(miniply::kPLYFaceElement) && reader.load_element())
        {
            if (reader.find_indices(indexes))
            {
                int numTris = 0;
                int numQuads = 0;
                int numPolys = 0;
                const uint32_t* counts = reader.get_list_counts(indexes[0]);
                for (int i = 0; i < (int)reader.num_rows(); ++i)
                {
                    if (counts[i] == 3) { numTris++; }
                    else if (counts[i] == 4) { numQuads++; }
                    else { numPolys++; }
                }
                if (numPolys > 0)
                {
                    LOG_ERROR("only triangles and quads are supported");
                    return false;
                }
                Eigen::Matrix<int, 3, -1> tris(3, numTris);
                Eigen::Matrix<int, 4, -1> quads(4, numQuads);
                if (numQuads == 0)
                {
                    reader.extract_list_property(indexes[0], miniply::PLYPropertyType::Int, tris.data());
                }
                else if (numTris == 0)
                {
                    reader.extract_list_property(indexes[0], miniply::PLYPropertyType::Int, quads.data());
                }
                else
                {
                    // both quads and triangles
                    Eigen::VectorX<int> data(numTris * 3 + numQuads * 4);
                    reader.extract_list_property(indexes[0], miniply::PLYPropertyType::Int, data.data());
                    int offset = 0;
                    numTris = 0;
                    numQuads = 0;
                    for (int i = 0; i < (int)reader.num_rows(); ++i)
                    {
                        if (counts[i] == 3)
                        {
                            tris.col(numTris++) = data.segment(offset, 3);
                            offset += 3;
                        }
                        else if (counts[i] == 4)
                        {
                            quads.col(numQuads++) = data.segment(offset, 4);
                            offset += 4;
                        }
                    }
                }
                newMesh.SetTriangles(tris);
                if (newMesh.HasTexcoords())
                {
                    newMesh.SetTexTriangles(tris);
                }
                newMesh.SetQuads(quads);
                if (newMesh.HasTexcoords())
                {
                    newMesh.SetTexQuads(quads);
                }
            }

            if (reader.find_properties(indexes, 1, "texcoord"))
            {
                const int totalSize = reader.sum_of_list_counts(indexes[0]);
                Eigen::Matrix<T, 2, -1> texcoords(2, totalSize / 2);
                reader.extract_list_property(indexes[0], MiniplyScalarFormat<float>(), texcoords.data());
                texcoords.row(1) = Eigen::RowVectorX<T>::Ones(texcoords.cols()) - texcoords.row(1);
                newMesh.SetTexcoords(texcoords);

                const uint32_t* counts = reader.get_list_counts(indexes[0]);
                Eigen::Matrix<int, 3, -1> texTris(3, newMesh.NumTriangles());
                Eigen::Matrix<int, 4, -1> texQuads(4, newMesh.NumQuads());
                if ((int)reader.num_rows() != (newMesh.NumTriangles() + newMesh.NumQuads()))
                {
                    LOG_ERROR("texcoords do not match the number of triangles and quads");
                    return false;
                }
                int numTris = 0;
                int numQuads = 0;
                int numPolys = 0;
                int offset = 0;
                for (int i = 0; i < (int)reader.num_rows(); ++i)
                {
                    if (counts[i] == 6)
                    {
                        texTris.col(numTris++) = Eigen::Vector3i(offset, offset + 1, offset + 2);
                        offset += 3;
                    }
                    else if (counts[i] == 8)
                    {
                        texQuads.col(numQuads++) = Eigen::Vector4i(offset, offset + 1, offset + 2, offset + 3);
                        offset += 4;
                    }
                    else
                    {
                        numPolys++;
                    }
                }
                if (numPolys > 0)
                {
                    LOG_ERROR("only triangles and quads are supported");
                    return false;
                }
                newMesh.SetTexTriangles(texTris);
                newMesh.SetTexQuads(texQuads);
            }
        }
        reader.next_element();
    }

    std::swap(mesh, newMesh);

    return true;
}

#else

template <class T>
bool PlyFileReader<T>::readPly(std::string /*filename*/, Mesh<T>&/*mesh*/)
{
    LOG_ERROR("no ply reader support");
    return false;
}

#endif

template class PlyFileReader<float>;
template class PlyFileReader<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
