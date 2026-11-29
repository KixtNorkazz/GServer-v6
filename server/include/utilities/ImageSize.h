#ifndef UTILITIES_IMAGESIZE_H
#define UTILITIES_IMAGESIZE_H


#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <utility>

namespace preagonal::utilities
{

inline std::pair<uint16_t, uint16_t> imageFileSize(const std::filesystem::path& file)
{
	std::ifstream f(file, std::ios::binary);
	unsigned char h[32]{};
	f.read(reinterpret_cast<char*>(h), sizeof(h));
	if (f.gcount() < 24) return {0, 0};
	auto be32 = [&](int o) { return (uint32_t(h[o]) << 24) | (uint32_t(h[o + 1]) << 16) | (uint32_t(h[o + 2]) << 8) | h[o + 3]; };
	if ((h[0] == 0x89 && h[1] == 'P') || (h[0] == 0x8A && h[1] == 'M'))
		return {static_cast<uint16_t>(std::min<uint32_t>(be32(16), 4096)), static_cast<uint16_t>(std::min<uint32_t>(be32(20), 4096))};
	if (h[0] == 'G' && h[1] == 'I' && h[2] == 'F')
		return {static_cast<uint16_t>(h[6] | (h[7] << 8)), static_cast<uint16_t>(h[8] | (h[9] << 8))};
	return {0, 0};
}

}

#endif
