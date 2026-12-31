#include <profile/pdbsymbols.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h.
#include <dbghelp.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace profile {

namespace {

class DbgHelpPdb : public PdbFile {
public:
    explicit DbgHelpPdb(const std::filesystem::path& path) {
        ::SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_EXACT_SYMBOLS | SYMOPT_NO_PROMPTS);
        if (!::SymInitializeW(session(), L"", FALSE)) {
            fail();
        }
        std::error_code ignored;
        const DWORD size = 0x10000000;   // of the module, which isn't at hand: larger than any of ours
        if (::SymLoadModuleExW(session(), nullptr, path.c_str(), nullptr, kBase, size, nullptr, 0) == 0) {
            const std::system_error error = lastError();
            ::SymCleanup(session());
            throw error;
        }
        IMAGEHLP_MODULEW64 module{};
        module.SizeOfStruct = sizeof(module);
        if (!::SymGetModuleInfoW64(session(), kBase, &module) || module.SymType != SymPdb) {
            ::SymCleanup(session());
            throw std::runtime_error("it has no symbols");
        }
        static_assert(sizeof(module.PdbSig70) == sizeof(id_.guid));
        std::memcpy(id_.guid.data(), &module.PdbSig70, id_.guid.size());
        id_.age = module.PdbAge;
    }
    ~DbgHelpPdb() override { ::SymCleanup(session()); }
    DbgHelpPdb(const DbgHelpPdb&) = delete;
    DbgHelpPdb& operator=(const DbgHelpPdb&) = delete;

    PdbId id() const override { return id_; }

    std::vector<Location> at(std::uint32_t offset) override {
        std::vector<Location> locations;
        const DWORD64 address = kBase + offset;
        const DWORD inlined = ::SymAddrIncludeInlineTrace(session(), address);
        DWORD context = 0;
        DWORD frame = 0;
        if (inlined != 0 && ::SymQueryInlineTrace(session(), address, INLINE_FRAME_CONTEXT_INIT, address, address, &context, &frame)) {
            for (DWORD i = 0; i < inlined; ++i) {
                add(locations, address, context + i);
            }
        }
        const DWORD64 start = add(locations, address, INLINE_FRAME_CONTEXT_IGNORE);
        if (start != 0) {
            addTwins(locations.back(), start);
        }
        return locations;
    }

    Checksum checksum(const std::string& file) override {
        Checksum result;
        DWORD kind = 0;
        DWORD size = 0;
        BYTE bytes[32] = {};
        if (::SymGetSourceFileChecksumW(session(), kBase, std::filesystem::u8path(file).c_str(), &kind, bytes, sizeof(bytes), &size) &&
            kind >= static_cast<DWORD>(Checksum::Kind::Md5) && kind <= static_cast<DWORD>(Checksum::Kind::Sha256) && size <= sizeof(bytes)) {
            result.kind = static_cast<Checksum::Kind>(kind);   // CodeView's numbers
            result.bytes.assign(bytes, bytes + size);
        }
        return result;
    }

private:
    static constexpr DWORD64 kBase = 0x10000000;

    HANDLE session() const { return const_cast<DbgHelpPdb*>(this); }   // any number of our own will do

    static std::system_error lastError() { return std::system_error(static_cast<int>(::GetLastError()), std::system_category()); }
    [[noreturn]] static void fail() { throw lastError(); }

    using Names = std::unordered_map<DWORD64, std::vector<std::string>>;

    static BOOL CALLBACK onName(SYMBOL_INFOW* symbol, ULONG, void* context) {
        constexpr ULONG kFunction = 5;        // SymTagFunction
        constexpr ULONG kPublicSymbol = 10;   // SymTagPublicSymbol: the linker's own list, which keeps the names it merged
        if (symbol->Tag == kFunction || symbol->Tag == kPublicSymbol) {
            std::vector<std::string>& names = (*static_cast<Names*>(context))[symbol->Address];
            std::string name = std::filesystem::path(static_cast<const wchar_t*>(symbol->Name)).u8string();
            if (std::find(names.begin(), names.end(), name) == names.end()) {
                names.push_back(std::move(name));
            }
        }
        return TRUE;
    }

    // The other names at a function's start. All are read at the first call: DbgHelp goes through every symbol even for one address.
    void addTwins(Location& function, DWORD64 start) {
        if (!namesRead_) {
            namesRead_ = true;
            ::SymEnumSymbolsW(session(), kBase, L"*", &DbgHelpPdb::onName, &names_);
        }
        const auto found = names_.find(start);
        if (found == names_.end()) {
            return;
        }
        for (const std::string& name : found->second) {
            if (name != function.function) {
                function.twins.push_back(name);
            }
        }
        std::sort(function.twins.begin(), function.twins.end());
    }

    // The start of the function it added, or 0.
    DWORD64 add(std::vector<Location>& locations, DWORD64 address, DWORD context) const {
        alignas(SYMBOL_INFOW) std::byte buffer[sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t)] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
        symbol->MaxNameLen = MAX_SYM_NAME;
        DWORD64 past = 0;
        if (!::SymFromInlineContextW(session(), address, context, &past, symbol)) {
            return 0;
        }
        Location location;
        location.function = std::filesystem::path(static_cast<const wchar_t*>(symbol->Name)).u8string();
        IMAGEHLP_LINEW64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD pastLine = 0;
        if (::SymGetLineFromInlineContextW(session(), address, context, 0, &pastLine, &line)) {
            location.line = line.LineNumber;
            location.file = std::filesystem::path(static_cast<const wchar_t*>(line.FileName)).u8string();
        }
        locations.push_back(std::move(location));
        return symbol->Address;
    }

    PdbId id_;
    Names names_;
    bool namesRead_ = false;
};

} // namespace

std::unique_ptr<PdbFile> openPdb(const std::filesystem::path& path) {
    return std::make_unique<DbgHelpPdb>(path);
}

} // namespace profile
