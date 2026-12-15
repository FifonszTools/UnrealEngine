// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/Shaders.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Schema.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

template<class TAccess>
Shaders<TAccess>::Shaders(n2io::ResidentImage* image) :
    image_{image} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> Shaders<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::ShaderIdTableUnit>>(TAccess{},
                                                                                           image_,
                                                                                           0u,
                                                                                           objects::Shader);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> Shaders<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::ShaderIdTableUnit, offsetof(format::ShaderIdTableUnit, names)>>(
        TAccess{},
        image_,
        0u,
        objects::Shader);
}

template<class TAccess>
n2io::Buffer<AccessAs<ShaderType, TAccess>> Shaders<TAccess>::types() const {
    return impl::bufferOf<ShaderType, n2io::TableColumnOf<format::ShaderIdTableUnit, offsetof(format::ShaderIdTableUnit, types)>>(
        TAccess{},
        image_,
        0u,
        objects::Shader);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<n2io::Proxy<AccessAs<ShaderInput, TAccess>>>> Shaders<TAccess>::inputs() const {
    return impl::bufferOf<n2io::Buffer<n2io::Proxy<ShaderInput>>,
                          n2io::TableColumnOf<format::ShaderIdTableUnit, offsetof(format::ShaderIdTableUnit, inputs)>>(
        TAccess{},
        image_,
        0u,
        objects::Shader);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<n2io::Proxy<AccessAs<ShaderParameter, TAccess>>>> Shaders<TAccess>::parameters() const {
    return impl::bufferOf<n2io::Buffer<n2io::Proxy<ShaderParameter>>,
                          n2io::TableColumnOf<format::ShaderIdTableUnit, offsetof(format::ShaderIdTableUnit, parameters)>>(
        TAccess{},
        image_,
        0u,
        objects::Shader);
}

template class DNA3API_TEMPLATE_CLASS_DEFN Shaders<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN Shaders<ReadOnly>;

}  // namespace dna3
