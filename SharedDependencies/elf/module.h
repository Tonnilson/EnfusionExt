#pragma once

// Linux counterpart of pe::module: the main executable as it is mapped in memory, described by its
// sections like a PE image. Only the members the plugins use are provided.
//
// Segments alone are too coarse: the Reforger server is linked with .rodata in the same read+execute
// PT_LOAD segment as .text, so a string search that skips code would skip every string. The section
// headers are read from /proc/self/exe; if that fails the PT_LOAD segments are used instead.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <elf.h>
#include <fstream>
#include <gsl/span>
#include <link.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace elf
{
    // One allocated section (or, as a fallback, one PT_LOAD segment) as it is mapped in memory.
    class segment
    {
    public:
        segment(std::string name, uintptr_t begin, size_t size, bool exec, bool write)
            : name_(std::move(name)), begin_(begin), size_(size), exec_(exec), write_(write)
        {
        }

        gsl::span<const uint8_t> as_bytes() const
        {
            return { reinterpret_cast<const uint8_t*>(begin_), size_ };
        }

        std::string_view name() const { return name_; }
        uintptr_t begin() const { return begin_; }
        uintptr_t end() const { return begin_ + size_; }
        bool contains_code() const { return exec_; }
        bool executable() const { return exec_; }
        bool readable() const { return true; }
        bool writable() const { return write_; }

    private:
        std::string name_;
        uintptr_t begin_;
        size_t size_;
        bool exec_;
        bool write_;
    };

    // Where the executable is mapped: its load bias and PT_LOAD segments.
    struct LoadLayout
    {
        uintptr_t base = 0;
        std::vector<segment> segments;
    };

    // dl_iterate_phdr reports the executable first.
    inline LoadLayout ReadLoadLayout()
    {
        LoadLayout layout;
        dl_iterate_phdr([](dl_phdr_info* info, size_t, void* data) -> int {
            auto* out = static_cast<LoadLayout*>(data);
            out->base = info->dlpi_addr;
            for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
                const ElfW(Phdr)& ph = info->dlpi_phdr[i];
                if (ph.p_type != PT_LOAD || ph.p_memsz == 0 || !(ph.p_flags & PF_R))
                    continue;
                out->segments.emplace_back("", info->dlpi_addr + ph.p_vaddr, ph.p_memsz, (ph.p_flags & PF_X) != 0, (ph.p_flags & PF_W) != 0);
            }
            return 1;
        }, &layout);
        return layout;
    }

    // Allocated sections from the executable file's section headers, kept only if they lie inside a mapped segment.
    inline std::vector<segment> ReadSections(const LoadLayout& layout, const char* path = "/proc/self/exe")
    {
        std::vector<segment> out;
        std::ifstream file(path, std::ios::binary);
        ElfW(Ehdr) eh{};
        if (!file.read(reinterpret_cast<char*>(&eh), sizeof(eh)) || std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0
            || eh.e_shentsize != sizeof(ElfW(Shdr)) || eh.e_shnum == 0 || eh.e_shstrndx >= eh.e_shnum)
            return out;

        std::vector<ElfW(Shdr)> headers(eh.e_shnum);
        file.seekg(static_cast<std::streamoff>(eh.e_shoff));
        if (!file.read(reinterpret_cast<char*>(headers.data()), static_cast<std::streamsize>(headers.size() * sizeof(ElfW(Shdr)))))
            return out;

        const ElfW(Shdr)& strtab = headers[eh.e_shstrndx];
        std::string names(strtab.sh_size, '\0');
        file.seekg(static_cast<std::streamoff>(strtab.sh_offset));
        if (!file.read(names.data(), static_cast<std::streamsize>(names.size())))
            return out;

        for (const auto& sh : headers) {
            // .bss (NOBITS) is kept: engine globals such as list heads live there. Thread-local
            // templates are not the memory the threads use, so they are left out.
            if (!(sh.sh_flags & SHF_ALLOC) || (sh.sh_flags & SHF_TLS) || sh.sh_size == 0)
                continue;

            const uintptr_t begin = layout.base + sh.sh_addr;
            const uintptr_t end = begin + sh.sh_size;
            bool inside = false;
            for (const auto& m : layout.segments)
                inside |= begin >= m.begin() && end <= m.end();
            if (!inside)
                continue;

            const char* name = sh.sh_name < names.size() ? names.c_str() + sh.sh_name : "";
            out.emplace_back(name, begin, sh.sh_size, (sh.sh_flags & SHF_EXECINSTR) != 0, (sh.sh_flags & SHF_WRITE) != 0);
        }
        return out;
    }

    class module
    {
    public:
        module() = default;
        explicit module(LoadLayout layout)
            : base_(layout.base), segments_(ReadSections(layout))
        {
            if (segments_.empty())
                segments_ = std::move(layout.segments);
        }

        // Load bias: 0 for a non-PIE executable, so rva_to(address - handle()) works either way.
        uintptr_t handle() const { return base_; }

        template <class T>
        T* rva_to(uintptr_t rva) const
        {
            return reinterpret_cast<T*>(base_ + rva);
        }

        gsl::span<const segment> segments() const { return { segments_.data(), segments_.size() }; }

        // .text, or the first executable section.
        gsl::span<const uint8_t> code_bytes() const
        {
            const segment* first = nullptr;
            for (const auto& s : segments_) {
                if (s.name() == ".text")
                    return s.as_bytes();
                if (!first && s.contains_code())
                    first = &s;
            }
            return first ? first->as_bytes() : gsl::span<const uint8_t>{};
        }

        bool contains(uintptr_t address) const
        {
            for (const auto& s : segments_) {
                if (address >= s.begin() && address < s.end())
                    return true;
            }
            return false;
        }

        bool empty() const { return segments_.empty(); }

    private:
        uintptr_t base_ = 0;
        std::vector<segment> segments_;
    };

    // The main executable, or nullptr if its layout couldn't be read.
    inline module* get_module()
    {
        static module* const instance = new module(ReadLoadLayout());
        return instance->empty() ? nullptr : instance;
    }
}
