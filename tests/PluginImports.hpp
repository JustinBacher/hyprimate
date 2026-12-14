#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include <dlfcn.h>
#include <link.h>
#include <unistd.h>

namespace hyprimate {

    // Tracks only slots this instance installed. A foreign replacement is an
    // ownership conflict; stop managing that entry rather than chaining through it.
    template <std::size_t N>
    class PluginImportOwnership {
      public:
        void install(const std::array<void **, N> &slots,
            const std::array<void *, N> &replacements,
            const void *generation) noexcept {
            clear();
            m_slots = slots;
            m_generation = generation;
            for (std::size_t index = 0; index < N; ++index) {
                if (slots[index] == nullptr) continue;
                m_previous[index] =
                    std::atomic_ref<void *>(*slots[index]).exchange(replacements[index]);
                m_owned[index] = true;
            }
        }

        void suspend() noexcept {
            m_suspended = true;
        }

        bool suspended() const noexcept {
            return m_suspended;
        }

        bool observe(const std::array<void **, N> &slots,
            const std::array<void *, N> &replacements,
            const void *generation) noexcept {
            m_suspended = false;
            if (generation != m_generation) {
                bool callback_slots_remain = false;
                for (std::size_t index = 0; index < N; ++index) {
                    if (current_slot(index, slots) &&
                        std::atomic_ref<void *>(*slots[index]).load() == replacements[index]) {
                        callback_slots_remain = true;
                        break;
                    }
                }
                if (!callback_slots_remain) {
                    clear();
                    return false;
                }
                // The DSO remained mapped across a registry-record change.
                // Keep each predecessor and ownership bit for slots still ours.
                m_generation = generation;
            }
            bool conflict = false;
            for (std::size_t index = 0; index < N; ++index) {
                if (!m_owned[index]) continue;
                if (!current_slot(index, slots) ||
                    std::atomic_ref<void *>(*slots[index]).load() != replacements[index]) {
                    m_owned[index] = false;
                    conflict = true;
                }
            }
            if (!conflict) return false;
            m_conflicted = true;
            if (m_reported) return false;
            m_reported = true;
            return true;
        }

        bool conflicted() const noexcept {
            return m_conflicted;
        }

        void restore(const std::array<void **, N> &slots,
            const std::array<void *, N> &replacements) noexcept {
            for (std::size_t index = 0; index < N; ++index) {
                if (!current_slot(index, slots)) continue;
                auto expected = replacements[index];
                std::atomic_ref<void *>(*slots[index])
                    .compare_exchange_strong(expected, m_previous[index]);
            }
            clear();
        }

        void clear() noexcept {
            m_slots = {};
            m_previous = {};
            m_owned = {};
            m_conflicted = false;
            m_reported = false;
            m_generation = nullptr;
            m_suspended = false;
        }

      private:
        bool current_slot(std::size_t index, const std::array<void **, N> &slots) const noexcept {
            return m_owned[index] && slots[index] != nullptr && slots[index] == m_slots[index];
        }

        std::array<void **, N> m_slots{};
        std::array<void *, N> m_previous{};
        std::array<bool, N> m_owned{};
        bool m_conflicted = false;
        bool m_reported = false;
        const void *m_generation = nullptr;
        bool m_suspended = false;
    };

#if defined(__x86_64__) && __SIZEOF_POINTER__ == 8
    namespace import_fixture {
        using Address = std::uintptr_t;

        inline bool add(Address base, Address offset, Address &result) noexcept {
            if (offset > std::numeric_limits<Address>::max() - base) return false;
            result = base + offset;
            return true;
        }

        inline bool contains(const dl_phdr_info &info,
            Address address,
            std::size_t size,
            unsigned flags,
            unsigned excluded_flags = 0) noexcept {
            for (std::size_t index = 0; index < info.dlpi_phnum; ++index) {
                const auto &segment = info.dlpi_phdr[index];
                Address begin = 0, end = 0;
                if (segment.p_type == PT_LOAD && (segment.p_flags & flags) == flags &&
                    (segment.p_flags & excluded_flags) == 0 &&
                    add(info.dlpi_addr, segment.p_vaddr, begin) &&
                    add(begin, segment.p_memsz, end) && address >= begin && address <= end &&
                    size <= end - address)
                    return true;
            }
            return false;
        }

        template <typename T>
        Address table_address(const dl_phdr_info &info, Address value, std::size_t size) noexcept {
            if (value == 0) return 0;
            const auto valid = [&](Address address) {
                return address % alignof(T) == 0 && contains(info, address, size, PF_R);
            };
            // Depending on the loader, d_ptr may already include the load bias.
            const bool absolute = valid(value);
            Address relocated = 0;
            const bool relative = add(info.dlpi_addr, value, relocated) && valid(relocated);
            if (absolute && relative && value != relocated) return 0;
            return absolute ? value : (relative ? relocated : 0);
        }

        inline bool writable_slot(
            const dl_phdr_info &info, Address address, Address page) noexcept {
            if (address % std::atomic_ref<void *>::required_alignment != 0 ||
                !contains(info, address, sizeof(void *), PF_R | PF_W, PF_X))
                return false;
            const auto slot_end = address + sizeof(void *);
            for (std::size_t index = 0; index < info.dlpi_phnum; ++index) {
                const auto &segment = info.dlpi_phdr[index];
                if (segment.p_type != PT_GNU_RELRO || segment.p_memsz == 0) continue;
                Address begin = 0, end = 0;
                if (!add(info.dlpi_addr, segment.p_vaddr, begin) ||
                    !add(begin, segment.p_memsz, end))
                    return false;
                begin -= begin % page;
                const auto remainder = end % page;
                if (remainder != 0 && !add(end, page - remainder, end)) return false;
                if (address < end && begin < slot_end) return false;
            }
            return true;
        }

        template <std::size_t N>
        std::array<void **, N> find_slots(const dl_phdr_info &info,
            const ElfW(Dyn) * dynamic,
            std::size_t dynamic_size,
            const std::array<const char *, N> &names,
            Address page) {
            const auto dynamic_address = reinterpret_cast<Address>(dynamic);
            if (dynamic_address % alignof(ElfW(Dyn)) != 0 ||
                dynamic_size % sizeof(ElfW(Dyn)) != 0 ||
                !contains(info, dynamic_address, dynamic_size, PF_R))
                return {};

            Address symbol_pointer = 0, string_pointer = 0, jump_pointer = 0;
            std::size_t symbol_entry = 0, string_size = 0, jump_size = 0;
            std::size_t rela_entry = 0;
            ElfW(Xword) plt_kind = 0;
            bool terminated = false;
            for (std::size_t index = 0; index < dynamic_size / sizeof(ElfW(Dyn)); ++index) {
                const auto &entry = dynamic[index];
                if (entry.d_tag == DT_NULL) {
                    terminated = true;
                    break;
                }
                switch (entry.d_tag) {
                    case DT_SYMTAB:
                        symbol_pointer = entry.d_un.d_ptr;
                        break;
                    case DT_SYMENT:
                        symbol_entry = entry.d_un.d_val;
                        break;
                    case DT_STRTAB:
                        string_pointer = entry.d_un.d_ptr;
                        break;
                    case DT_STRSZ:
                        string_size = entry.d_un.d_val;
                        break;
                    case DT_JMPREL:
                        jump_pointer = entry.d_un.d_ptr;
                        break;
                    case DT_PLTRELSZ:
                        jump_size = entry.d_un.d_val;
                        break;
                    case DT_PLTREL:
                        plt_kind = entry.d_un.d_val;
                        break;
                    case DT_RELAENT:
                        rela_entry = entry.d_un.d_val;
                        break;
                    default:
                        break;
                }
            }
            if (!terminated || symbol_entry != sizeof(ElfW(Sym)) ||
                rela_entry != sizeof(ElfW(Rela)) || plt_kind != DT_RELA || string_size == 0 ||
                jump_size == 0 || jump_size % rela_entry != 0)
                return {};

            const auto symbols = table_address<ElfW(Sym)>(info, symbol_pointer, symbol_entry);
            const auto strings = table_address<char>(info, string_pointer, string_size);
            const auto jump = table_address<ElfW(Rela)>(info, jump_pointer, jump_size);
            if (symbols == 0 || strings <= symbols || jump == 0) return {};

            // In the supported fixture layout .dynstr follows .dynsym. Bound
            // each referenced symbol by both that boundary and the readable load.
            const auto symbol_limit = (strings - symbols) / symbol_entry;
            const auto *relocations = reinterpret_cast<const ElfW(Rela) *>(jump);
            std::array<void **, N> result{};
            for (std::size_t index = 0; index < jump_size / rela_entry; ++index) {
                const auto &relocation = relocations[index];
                if (ELF64_R_TYPE(relocation.r_info) != R_X86_64_JUMP_SLOT) continue;
                const auto symbol_index = ELF64_R_SYM(relocation.r_info);
                if (symbol_index >= symbol_limit) return {};
                const auto symbol = symbols + symbol_index * symbol_entry;
                if (!contains(info, symbol, symbol_entry, PF_R)) return {};
                const auto name_offset = reinterpret_cast<const ElfW(Sym) *>(symbol)->st_name;
                if (name_offset >= string_size) return {};
                const auto *name = reinterpret_cast<const char *>(strings + name_offset);
                if (!std::memchr(name, '\0', string_size - name_offset)) return {};

                Address slot = 0;
                if (!add(info.dlpi_addr, relocation.r_offset, slot) ||
                    !writable_slot(info, slot, page))
                    continue;
                for (std::size_t item = 0; item < N; ++item) {
                    if (std::strcmp(name, names[item]) == 0)
                        result[item] = reinterpret_cast<void **>(slot);
                }
            }
            return result;
        }
    }  // namespace import_fixture
#endif

    // Locate writable PLT slots in the loaded test fixture without changing protections.
    template <std::size_t N>
    std::array<void **, N> writable_plugin_imports(
        void *library, const std::array<const char *, N> &names) {
#if defined(__x86_64__) && __SIZEOF_POINTER__ == 8
        link_map *map = nullptr;
        if (library == nullptr || dlinfo(library, RTLD_DI_LINKMAP, &map) != 0 || map == nullptr ||
            map->l_ld == nullptr)
            return {};
        const auto page = getpagesize();
        if (page <= 0) return {};
        struct Search {
            const link_map &map;
            const std::array<const char *, N> &names;
            import_fixture::Address page;
            std::array<void **, N> result{};
        } search{*map, names, static_cast<import_fixture::Address>(page)};
        const auto matched = dl_iterate_phdr(
            [](dl_phdr_info *info, std::size_t, void *data) {
                auto &search = *static_cast<Search *>(data);
                if (info->dlpi_addr != search.map.l_addr) return 0;
                for (std::size_t index = 0; index < info->dlpi_phnum; ++index) {
                    const auto &segment = info->dlpi_phdr[index];
                    import_fixture::Address address = 0;
                    if (segment.p_type != PT_DYNAMIC ||
                        !import_fixture::add(info->dlpi_addr, segment.p_vaddr, address) ||
                        address != reinterpret_cast<import_fixture::Address>(search.map.l_ld))
                        continue;
                    search.result = import_fixture::find_slots(
                        *info, search.map.l_ld, segment.p_memsz, search.names, search.page);
                    return 1;
                }
                return 0;
            },
            &search);
        if (matched == 1) return search.result;
#endif
        return {};
    }
}  // namespace hyprimate
