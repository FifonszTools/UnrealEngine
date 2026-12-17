// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <geo/DracoFileFormat.h>
#include <geo/Mesh.h>
#include <carbon/io/Utils.h>

// set by CMake when the draco target exists (GEOMETRY_ENABLE_DRACO); without it the reader and writer log an error
#if defined(GEO_ENABLE_DRACO)
    #define CARBON_ENABLE_DRACO
#endif

#if defined(__clang__)
    _Pragma("clang diagnostic ignored \"-Wdeprecated-copy-with-user-provided-copy\"")
    _Pragma("clang diagnostic ignored \"-Wignored-qualifiers\"")
#elif defined(__GNUC__)
    #pragma GCC diagnostic ignored "-Wignored-qualifiers"
    #pragma GCC diagnostic ignored "-Wdeprecated-copy"
    #pragma GCC diagnostic ignored "-Wbool-compare"
#elif defined(_MSC_VER)
__pragma(warning(disable:4127)) // if constexpr warning
#endif

#if defined(CARBON_ENABLE_DRACO)
    #include <draco/compression/decode.h>
    #include <draco/compression/encode.h>
    #include <draco/compression/expert_encode.h>
#endif

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

#if defined(CARBON_ENABLE_DRACO)

// decoder code based on https://github.com/google/draco/blob/master/src/draco/tools/draco_decoder.cc

template <class T>
bool DracoFileReader<T>::readDraco(std::string filename, Mesh<T>& mesh)
{
    // merge all the parsed data
    Mesh<T> newMesh;

    const std::string& data = TITAN_NAMESPACE::ReadFile(filename);
    if (data.empty()) {
        LOG_ERROR("Failed to load draco file {}", filename);
        return false;
    }

    // Create a draco decoding buffer. Note that no data is copied in this step.
    draco::DecoderBuffer buffer;
    buffer.Init(data.data(), data.size());

    // Decode the input data into a geometry.
    auto type_statusor = draco::Decoder::GetEncodedGeometryType(&buffer);

    auto printDracoError = [&](const draco::Status& status) {
        return TITAN_NAMESPACE::fmt::format("Failed to decode draco file \"{}\": error {}", filename, status.error_msg());
    };

    if (!type_statusor.ok()) {
        LOG_ERROR(printDracoError(type_statusor.status()));
        return false;
    }
    const draco::EncodedGeometryType geom_type = type_statusor.value();
    if (geom_type == draco::TRIANGULAR_MESH) {
        draco::Decoder decoder;
        auto statusor = decoder.DecodeMeshFromBuffer(&buffer);
        if (!statusor.ok()) {
            LOG_ERROR(printDracoError(type_statusor.status()));
            return false;
        }
        std::unique_ptr<draco::Mesh> dracoMesh = std::move(statusor).value();

        const draco::PointAttribute *const positionAtt = dracoMesh->GetNamedAttribute(draco::GeometryAttribute::POSITION);
        if (positionAtt == nullptr || positionAtt->size() == 0) {
            return false;  // Position attribute must be valid.
        }
        Eigen::Matrix<T, 3, -1> vertices(3, positionAtt->size());
        for (draco::AttributeValueIndex i(0); i < static_cast<uint32_t>(positionAtt->size()); ++i) {
            if (!positionAtt->ConvertValue<T, 3>(i, &vertices(0, i.value()))) {
                return false;
            }
        }
        newMesh.SetVertices(vertices);

        Eigen::Matrix<T, 2, -1> texcoords;
        const draco::PointAttribute *const texAtt = dracoMesh->GetNamedAttribute(draco::GeometryAttribute::TEX_COORD);
        if (texAtt && texAtt->size() > 0) {
            texcoords.resize(2, texAtt->size());
            for (draco::AttributeValueIndex i(0); i < static_cast<uint32_t>(texAtt->size()); ++i) {
            if (!texAtt->ConvertValue<T, 2>(i, &texcoords(0, i.value()))) {
                    return false;
                }
            }
            texcoords.row(1) = Eigen::RowVectorX<T>::Ones(texcoords.cols()) - texcoords.row(1);
            newMesh.SetTexcoords(texcoords);
        }

        Eigen::Matrix<int, 3, -1> triangles(3, dracoMesh->num_faces());
        Eigen::Matrix<int, 3, -1> texTriangles(3, dracoMesh->num_faces());

        for (draco::FaceIndex i(0); i < dracoMesh->num_faces(); ++i) {
            for (int j = 0; j < 3; ++j) {
                const draco::PointIndex vert_index = dracoMesh->face(i)[j];
                triangles(j, i.value()) = positionAtt->mapped_index(vert_index).value();
                if (texcoords.size() > 0) {
                    texTriangles(j, i.value()) = texAtt->mapped_index(vert_index).value();
                }
            }
        }
        newMesh.SetTriangles(triangles);
        if (texcoords.size() > 0) {
            newMesh.SetTexTriangles(texTriangles);
        }
    } else if (geom_type == draco::POINT_CLOUD) {
        // Failed to decode it as mesh, so let's try to decode it as a point cloud.
        draco::Decoder decoder;
        auto statusor = decoder.DecodePointCloudFromBuffer(&buffer);
        if (!statusor.ok()) {
            LOG_ERROR(printDracoError(type_statusor.status()));
            return false;
        }
        const std::unique_ptr<draco::PointCloud> pc = std::move(statusor).value();

        const draco::PointAttribute *const att = pc->GetNamedAttribute(draco::GeometryAttribute::POSITION);
        if (att == nullptr || att->size() == 0) {
            return false;  // Position attribute must be valid.
        }
        Eigen::Matrix<T, 3, -1> vertices(3, att->size());
        for (draco::AttributeValueIndex i(0); i < static_cast<uint32_t>(att->size()); ++i) {
            if (!att->ConvertValue<T, 3>(i, &vertices(0, i.value()))) {
                return false;
            }
        }
        newMesh.SetVertices(vertices);
    }

    std::swap(mesh, newMesh);

    return true;
}

template <typename T> enum draco::DataType MapDataType();
template <> enum draco::DataType MapDataType<float>() { return draco::DT_FLOAT32; }
template <> enum draco::DataType MapDataType<double>() { return draco::DT_FLOAT64; }

template <class T>
bool DracoFileWriter<T>::writeDraco(const Mesh<T>& mesh, const std::string& filename, const Options& options)
{
    if (mesh.NumQuads() > 0) {
        LOG_ERROR("draco format only supports triangle meshes");
        return false;
    }

    std::unique_ptr<draco::Mesh> dracoMesh(new draco::Mesh());
    dracoMesh->SetNumFaces(mesh.NumTriangles());
    auto dracoPointCloud = static_cast<draco::PointCloud *>(dracoMesh.get());
    if (mesh.NumTriangles() > 0) {
        dracoPointCloud->set_num_points(mesh.NumTriangles() * 3);
    } else {
        dracoPointCloud->set_num_points(mesh.NumVertices());
    }

    int positionAttId = -1;
    int texcoordAttId = -1;
    const bool useIdentityMapping = (mesh.NumTriangles() == 0);
    // Add attributes if they are present in the input data.
    if (mesh.NumVertices() > 0) {
        draco::GeometryAttribute va;
        // TODO: support DT_FLOAT64
        va.Init(draco::GeometryAttribute::POSITION, nullptr, 3, MapDataType<T>(), false, sizeof(float) * 3, 0);
        positionAttId = dracoPointCloud->AddAttribute(va, useIdentityMapping, mesh.NumVertices());
    }
    if (options.withTexture && mesh.NumTexcoords() > 0) {
        draco::GeometryAttribute va;
        va.Init(draco::GeometryAttribute::TEX_COORD, nullptr, 2, MapDataType<T>(), false, sizeof(float) * 2, 0);
        texcoordAttId = dracoPointCloud->AddAttribute(va, useIdentityMapping, mesh.NumTexcoords());
    }

    // write vertices
    if (mesh.NumVertices() > 0) {
        for (int i = 0; i < mesh.NumVertices(); ++i) {
            dracoPointCloud->attribute(positionAttId)->SetAttributeValue(draco::AttributeValueIndex(i), &mesh.Vertices()(0, i));
        }
    }

    // write texcoords
    if (options.withTexture && mesh.NumTexcoords() > 0) {
        for (int i = 0; i < mesh.NumTexcoords(); ++i) {
            Eigen::Vector2<T> texcoord = mesh.Texcoords().col(i);
            texcoord[1] = T(1) - texcoord[1];
            dracoPointCloud->attribute(texcoordAttId)->SetAttributeValue(draco::AttributeValueIndex(i), &texcoord);
        }
    }

    for (int i = 0; i < mesh.NumTriangles(); ++i) {
        for (int k = 0; k < 3; ++k) {
            const draco::PointIndex vID(3 * i + k);
            dracoPointCloud->attribute(positionAttId)->SetPointMapEntry(vID, draco::AttributeValueIndex(mesh.Triangles()(k, i)));
            if (options.withTexture && mesh.NumTexcoords() > 0) {
                dracoPointCloud->attribute(texcoordAttId)->SetPointMapEntry(vID, draco::AttributeValueIndex(mesh.TexTriangles()(k, i)));
            }
        }
    }

    for (draco::FaceIndex i(0); i < mesh.NumTriangles(); ++i) {
        draco::Mesh::Face face;
        for (int c = 0; c < 3; ++c) {
            face[c] = 3 * i.value() + c;
        }
        dracoMesh->SetFace(i, face);
    }

    // Convert compression level to speed (that 0 = slowest, 10 = fastest).
    const int speed = 10 - options.compressionLevel;

    draco::Encoder encoder;
    encoder.SetAttributeQuantization(draco::GeometryAttribute::POSITION, options.positionQuantization);
    encoder.SetAttributeQuantization(draco::GeometryAttribute::TEX_COORD, options.texcoordQuantization);
    encoder.SetSpeedOptions(speed, speed);

    // Encode the geometry.
    draco::EncoderBuffer buffer;
    if (mesh.NumTriangles() > 0) {
        const draco::Status status = encoder.EncodeMeshToBuffer(*dracoMesh, &buffer);
        if (!status.ok()) {
            LOG_ERROR("Failed to encode the mesh in draco format: {}", status.error_msg());
            return false;
        }
    } else {
        const draco::Status status = encoder.EncodePointCloudToBuffer(*dracoPointCloud, &buffer);
        if (!status.ok()) {
            LOG_ERROR("Failed to encode the point cloud in draco format: {}", status.error_msg());
            return false;
        }
    }

    // Save the encoded geometry into a file.
    WriteFile(filename, std::string(buffer.data(), buffer.size()));

    return true;
}

#else

template <class T>
bool DracoFileReader<T>::readDraco(std::string /*filename*/, Mesh<T>&/*mesh*/)
{
    LOG_ERROR("no draco reader support");
    return false;
}

template <class T>
bool DracoFileWriter<T>::writeDraco(const Mesh<T>& /*mesh*/, const std::string& /*filename*/, const Options& /*options*/)
{
    LOG_ERROR("no draco reader support");
    return false;
}

#endif

template class DracoFileReader<float>;
template class DracoFileReader<double>;
template class DracoFileWriter<float>;
template class DracoFileWriter<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)
