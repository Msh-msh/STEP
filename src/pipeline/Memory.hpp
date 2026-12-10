//
// Created by Alex Chi on 2019-07-02.
//

#ifndef RISCV_SIMULATOR_MEMORY_HPP
#define RISCV_SIMULATOR_MEMORY_HPP

#include "Common.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <unordered_map>
#include <vector>

namespace step::pipeline {

class Memory {
    static constexpr std::uint32_t pageSize = 4096;
    using Page = std::array<std::uint8_t, pageSize>;
    std::unordered_map<std::uint32_t, Page> pages;

public:
    void clear() { pages.clear(); }

    void load(std::uint32_t addr, const std::vector<std::uint8_t>& bytes) {
        for (std::size_t start = 0; start < bytes.size();) {
            const auto offset = addr % pageSize;
            const auto count = std::min<std::size_t>(pageSize - offset, bytes.size() - start);
            auto& page = pages[addr / pageSize];
            std::copy_n(bytes.data() + start, count, page.data() + offset);
            addr += static_cast<std::uint32_t>(count);
            start += count;
        }
    }

    // The pipeline checks natural alignment, so each 1/2/4 byte access stays within one page.
    Immediate read(std::uint32_t addr, unsigned width) const {
        const auto it = pages.find(addr / pageSize);
        if (it == pages.end()) return 0;
        const auto offset = addr % pageSize;
        Immediate value = 0;
        for (unsigned i = 0; i < width; ++i)
            value |= Immediate{it->second[offset + i]} << (8 * i);
        return value;
    }

    void write(std::uint32_t addr, unsigned width, Immediate value) {
        auto& page = pages[addr / pageSize];
        const auto offset = addr % pageSize;
        for (unsigned i = 0; i < width; ++i)
            page[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
};

}  // namespace step::pipeline


#endif //RISCV_SIMULATOR_MEMORY_HPP
