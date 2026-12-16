// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UbaObjectFileImportLib.h"

namespace uba
{
	bool IsImportLib(const u8* data, u64 dataSize)
	{
		return dataSize > 5 && memcmp(data, "!<arch>", 5) == 0;
	}

	bool ObjectFileImportLib::Parse(Logger& logger, ObjectFileParseMode parseMode, const tchar* hint)
	{
#if PLATFORM_WINDOWS

		u8* pos = m_data;
		pos += IMAGE_ARCHIVE_START_SIZE;
		//auto& header = *(IMAGE_ARCHIVE_MEMBER_HEADER*)pos;
		pos += sizeof(IMAGE_ARCHIVE_MEMBER_HEADER);
		
		u32 symbolCount = _byteswap_ulong(*(u32*)pos);
		pos += sizeof(u32);

		u32* symbolOffsets = (u32*)pos;
		pos += sizeof(u32)*symbolCount;

		struct ImpSymbol { std::string name; u32 index; }; // Name after "__imp_"
		Vector<ImpSymbol> impSymbols;
		bool hasEcSymbols = false;
		for (u32 i=0; i!=symbolCount; ++i)
		{
			u32 symbolOffset = _byteswap_ulong(symbolOffsets[i]);(void)symbolOffset;
			auto symbolStr = (char*)pos;
			std::string symbol(symbolStr);
			pos += symbol.size() + 1;
			if (i == 0)
			{
				m_libName = symbol.data() + strlen("__IMPORT_DESCRIPTOR_");
			}
			if (i < 3) // Skip the predefined symbols
				continue;
			if (strncmp(symbol.data(), "__imp_", 6) == 0)
			{
				impSymbols.push_back({ symbol.substr(6), i });
				continue;
			}

			StringKey key = ToStringKeyRaw(symbol.data(), symbol.size());
			m_exports.try_emplace(key, ExportInfo{ std::move(symbol), true, i });
		}

		// Arm64EC libs list only the import descriptors in the linker members. All symbols are in the /<ECSYMBOLS>/ member that follows them.
		for (u8* member = m_data + IMAGE_ARCHIVE_START_SIZE; member + sizeof(IMAGE_ARCHIVE_MEMBER_HEADER) <= m_data + m_dataSize;)
		{
			auto& header = *(IMAGE_ARCHIVE_MEMBER_HEADER*)member;
			u8* memberData = member + sizeof(IMAGE_ARCHIVE_MEMBER_HEADER);
			if (memcmp(header.Name, "/<ECSYMBOLS>/", 13) == 0)
			{
				hasEcSymbols = true;
				u32 ecSymbolCount;
				memcpy(&ecSymbolCount, memberData, sizeof(u32)); // Members are only 2-byte aligned
				auto memberIndices = (u16*)(memberData + sizeof(u32));
				auto symbolStr = (char*)(memberIndices + ecSymbolCount);
				for (u32 i=0; i!=ecSymbolCount; ++i)
				{
					std::string symbol(symbolStr);
					symbolStr += symbol.size() + 1;
					if (strncmp(symbol.data(), "__IMPORT_DESCRIPTOR_", 20) == 0 || symbol == "__NULL_IMPORT_DESCRIPTOR" || symbol[0] == 0x7f)
						continue;
					u32 index = symbolCount + memberIndices[i]; // Keeps the member order
					if (strncmp(symbol.data(), "__imp_", 6) == 0)
					{
						impSymbols.push_back({ symbol.substr(6), index });
						continue;
					}
					u16 arm64ecMangle = DemangleArm64EC(symbol);
					StringKey key = ToStringKeyRaw(symbol.data(), symbol.size());
					auto res = m_exports.try_emplace(key, ExportInfo{ std::move(symbol), true, index });
					if (arm64ecMangle)
						res.first->second.arm64ecMangle = arm64ecMangle;
				}
				break;
			}
			if (header.Name[0] != '/' || (header.Name[1] != ' ' && header.Name[1] != '/')) // Past the linker and long names members
				break;
			u64 memberSize = strtoull((const char*)header.Size, nullptr, 10);
			member = memberData + ((memberSize + 1) & ~1ull);
		}

		// A function has a thunk symbol next to its "__imp_" symbol. A data export only has the "__imp_" symbol.
		for (auto& symbol : impSymbols)
		{
			auto findIt = m_exports.find(ToStringKeyRaw(symbol.name.data(), symbol.name.size()));
			if (findIt != m_exports.end())
				findIt->second.isData = false;
		}
		for (auto& symbol : impSymbols)
		{
			const std::string& name = symbol.name;
			StringKey key = ToStringKeyRaw(name.data(), name.size());
			if (m_exports.find(key) != m_exports.end())
				continue;
			if (hasEcSymbols && strncmp(name.data(), "aux_", 4) == 0) // "__imp_aux_<function>" is the Arm64EC auxiliary IAT entry of that function
			{
				auto functionIt = m_exports.find(ToStringKeyRaw(name.data() + 4, name.size() - 4));
				if (functionIt != m_exports.end() && !functionIt->second.isData)
					continue;
			}
			m_exports.try_emplace(key, ExportInfo{ name, true, symbol.index });
		}

		return true;
#else
		return false;
#endif
	}

	const char* ObjectFileImportLib::GetLibName()
	{
		return m_libName.c_str();
	}
}
