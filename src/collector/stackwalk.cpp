#include "stackwalk.h"

#include <psapi.h>

#include <cstring>
#include <filesystem>
#include <mutex>
#include <type_traits>
#include <utility>

namespace profile {

namespace {

struct CloseIt {
    using pointer = HANDLE;
    void operator()(HANDLE handle) const {
        if (handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle);
        }
    }
};
using Handle = std::unique_ptr<std::remove_pointer_t<HANDLE>, CloseIt>;

struct Headers {
    std::uint64_t size = 0;
    std::uint32_t functions = 0;
    std::uint32_t functionCount = 0;
    std::uint32_t debug = 0;
    std::uint32_t debugCount = 0;
};

// The functions with __try hold nothing that needs a destructor. What can go wrong in them: a damaged file, and a file on a drive that is gone.

bool readHeaders(const std::byte* view, Headers& headers) {
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(view);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(view + dos->e_lfanew);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE) {
            return false;
        }
        if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            headers.size = reinterpret_cast<const IMAGE_NT_HEADERS32*>(nt)->OptionalHeader.SizeOfImage;
            return true;   // resources only, in a 64-bit process
        }
        headers.size = nt->OptionalHeader.SizeOfImage;
        const auto inside = [&](const IMAGE_DATA_DIRECTORY& part) {
            return part.VirtualAddress != 0 && part.VirtualAddress < headers.size && part.Size <= headers.size - part.VirtualAddress;
        };
        const IMAGE_DATA_DIRECTORY& functions = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        if (nt->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 && inside(functions)) {
            headers.functions = functions.VirtualAddress;
            headers.functionCount = functions.Size / sizeof(RUNTIME_FUNCTION);
        }
        const IMAGE_DATA_DIRECTORY& debug = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        if (inside(debug)) {
            headers.debug = debug.VirtualAddress;
            headers.debugCount = debug.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct CodeView {
    PdbId id;
    char path[1024] = {};
};

bool readCodeView(const std::byte* view, std::uint64_t size, std::uint32_t debug, std::uint32_t count, CodeView& found) {
    constexpr std::uint32_t kRsds = 0x53445352;
    constexpr std::size_t kPathAt = 24;   // after "RSDS", the GUID and the age
    __try {
        const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(view + debug);
        for (std::uint32_t i = 0; i < count; ++i) {
            const IMAGE_DEBUG_DIRECTORY& entry = entries[i];
            if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.SizeOfData <= kPathAt || entry.AddressOfRawData >= size ||
                entry.SizeOfData > size - entry.AddressOfRawData) {
                continue;
            }
            const std::byte* data = view + entry.AddressOfRawData;
            if (*reinterpret_cast<const std::uint32_t*>(data) != kRsds) {
                continue;
            }
            std::memcpy(found.id.guid.data(), data + 4, found.id.guid.size());
            std::memcpy(&found.id.age, data + 20, sizeof(found.id.age));
            std::size_t length = entry.SizeOfData - kPathAt;
            length = length < sizeof(found.path) - 1 ? length : sizeof(found.path) - 1;
            std::memcpy(found.path, data + kPathAt, length);
            return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// The entry of the function that `offset` is in. The linker may have moved it: then an entry says where it is.
RUNTIME_FUNCTION* findFunction(const std::byte* view, std::uint64_t size, std::uint32_t table, std::uint32_t count, std::uint32_t offset) {
    constexpr int kMostSteps = 32;
    __try {
        const auto* functions = reinterpret_cast<const RUNTIME_FUNCTION*>(view + table);
        std::uint32_t from = 0;
        std::uint32_t to = count;
        while (from < to) {
            const std::uint32_t middle = from + (to - from) / 2;
            const RUNTIME_FUNCTION* function = functions + middle;
            if (offset < function->BeginAddress) {
                to = middle;
            } else if (offset >= function->EndAddress) {
                from = middle + 1;
            } else {
                for (int i = 0; (function->UnwindData & 1) != 0; ++i) {
                    const std::uint32_t at = function->UnwindData & ~1u;
                    if (i == kMostSteps || at > size - sizeof(RUNTIME_FUNCTION)) {
                        return nullptr;
                    }
                    function = reinterpret_cast<const RUNTIME_FUNCTION*>(view + at);
                }
                return function->UnwindData <= size - 8 ? const_cast<RUNTIME_FUNCTION*>(function) : nullptr;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

// The register the function keeps its frame in, by its number; 0: none. Parts of a function name the part they belong to.
int frameRegister(const std::byte* view, std::uint64_t size, const RUNTIME_FUNCTION* function) {
    constexpr int kMostParts = 32;
    for (int i = 0; i < kMostParts && function->UnwindData <= size - 8; ++i) {
        const auto* info = reinterpret_cast<const std::uint8_t*>(view + function->UnwindData);
        const int number = info[3] & 15;
        if (number != 0 || ((info[0] >> 3) & UNW_FLAG_CHAININFO) == 0) {
            return number;
        }
        function = reinterpret_cast<const RUNTIME_FUNCTION*>(info + 4 + ((info[2] + 1u) & ~1u) * 2u);
    }
    return 0;
}

bool unwindGuarded(CONTEXT& context, const std::byte* view, std::uint64_t imageSize, std::uint64_t base, RUNTIME_FUNCTION* function,
                   std::uint64_t copy, std::uint64_t stack, std::size_t size) {
    __try {
        const std::uint64_t moved = copy - stack;   // may wrap around
        DWORD64* frame = nullptr;
        DWORD64 frameBefore = 0;
        if (const int number = frameRegister(view, imageSize, function)) {
            frame = &context.Rax + number;   // CONTEXT has them in the order of their numbers
            *frame += moved;
            frameBefore = *frame;
        }
        context.Rsp += moved;
        void* handlerData = nullptr;
        DWORD64 establisher = 0;
        const auto image = reinterpret_cast<DWORD64>(view);
        ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip - base + image, function, &context, &handlerData, &establisher, nullptr);
        if (context.Rsp >= copy && context.Rsp <= copy + size) {
            context.Rsp -= moved;   // else it came from the stack: where an exception was raised
        }
        if (frame != nullptr && *frame == frameBefore) {
            *frame -= moved;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string utf8(const std::wstring& text) {
    return std::filesystem::path(text).u8string();
}

// The mapped file at the address, as \Device\...; empty: none.
std::wstring mappedFile(HANDLE process, std::uint64_t address) {
    std::wstring name(32768, L'\0');
    name.resize(::GetMappedFileNameW(process, reinterpret_cast<void*>(address), name.data(), static_cast<DWORD>(name.size())));
    return name;
}

} // namespace

std::unique_ptr<ImageFile> ImageFile::open(const std::wstring& devicePath) {
    const Handle file(::CreateFileW((L"\\\\?\\GLOBALROOT" + devicePath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, 0, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    const Handle mapping(::CreateFileMappingW(file.get(), nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr));
    if (!mapping) {
        return nullptr;
    }
    std::unique_ptr<ImageFile> image(new ImageFile());
    image->view_ = static_cast<const std::byte*>(::MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
    Headers headers;
    if (image->view_ == nullptr || !readHeaders(image->view_, headers)) {
        return nullptr;
    }
    image->size_ = headers.size;
    image->functions_ = headers.functions;
    image->functionCount_ = headers.functionCount;
    image->debug_ = headers.debug;
    image->debugCount_ = headers.debugCount;
    image->readPdb();
    return image;
}

ImageFile::~ImageFile() {
    if (view_ != nullptr) {
        ::UnmapViewOfFile(view_);
    }
}

void ImageFile::readPdb() {
    CodeView found;
    if (debugCount_ != 0 && readCodeView(view_, size_, debug_, debugCount_, found)) {
        hasPdb_ = true;
        pdb_ = found.id;
        pdbPath_ = found.path;
    }
}

bool ImageFile::hasFunction(std::uint32_t offset) const {
    return functionCount_ != 0 && findFunction(view_, size_, functions_, functionCount_, offset) != nullptr;
}

bool ImageFile::unwind(CONTEXT& context, std::uint64_t base, const std::byte* copy, std::uint64_t stack, std::size_t size) const {
    RUNTIME_FUNCTION* function =
        functionCount_ == 0 ? nullptr : findFunction(view_, size_, functions_, functionCount_, static_cast<std::uint32_t>(context.Rip - base));
    return function != nullptr && unwindGuarded(context, view_, size_, base, function, reinterpret_cast<std::uint64_t>(copy), stack, size);
}

const LoadedModules::Entry* LoadedModules::known(std::uint64_t address) const {
    auto at = loaded_.upper_bound(address);
    if (at == loaded_.begin()) {
        return nullptr;
    }
    --at;
    return address - at->first < at->second->module.size ? at->second : nullptr;
}

const LoadedModules::Entry* LoadedModules::at(std::uint64_t address) {
    {
        const std::shared_lock<std::shared_mutex> lock(mutex_);
        if (const Entry* entry = known(address)) {
            return entry;
        }
    }
    MEMORY_BASIC_INFORMATION memory{};
    if (::VirtualQueryEx(process_, reinterpret_cast<void*>(address), &memory, sizeof(memory)) == 0 || memory.State != MEM_COMMIT ||
        memory.Type != MEM_IMAGE) {
        return nullptr;
    }
    const std::unique_lock<std::shared_mutex> lock(mutex_);
    if (const Entry* entry = known(address)) {
        return entry;   // another thread was first
    }
    const std::wstring path = mappedFile(process_, address);
    if (path.empty()) {
        return nullptr;
    }
    auto entry = std::make_unique<Entry>();
    entry->file = ImageFile::open(path);
    Module& module = entry->module;
    module.path = utf8(path);
    module.pid = pid_;
    module.base = reinterpret_cast<std::uint64_t>(memory.AllocationBase);
    module.to = ~std::uint64_t{0};
    const auto freed = freeFrom_.find(module.base);
    module.from = freed == freeFrom_.end() ? 0 : freed->second;
    if (entry->file) {
        module.size = entry->file->size();
        module.hasPdb = entry->file->hasPdb();
        module.pdb = entry->file->pdb();
        module.pdbPath = entry->file->pdbPath();
    }
    if (address - module.base >= module.size) {   // no file, or another one than what is loaded
        entry->file.reset();
        module.size = reinterpret_cast<std::uint64_t>(memory.BaseAddress) + memory.RegionSize - module.base;
    }
    loaded_[module.base] = entry.get();
    entries_.push_back(std::move(entry));
    return entries_.back().get();
}

bool LoadedModules::isMadeCode(std::uint64_t address) const {
    constexpr DWORD kRuns = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    MEMORY_BASIC_INFORMATION memory{};
    return ::VirtualQueryEx(process_, reinterpret_cast<void*>(address), &memory, sizeof(memory)) != 0 && memory.State == MEM_COMMIT &&
           memory.Type != MEM_IMAGE && (memory.Protect & kRuns) != 0;
}

void LoadedModules::recheck(std::uint64_t now) {
    std::vector<Entry*> loaded;
    {
        const std::shared_lock<std::shared_mutex> lock(mutex_);
        for (const auto& [base, entry] : loaded_) {
            loaded.push_back(entry);
        }
    }
    std::vector<Entry*> gone;
    for (Entry* entry : loaded) {
        MEMORY_BASIC_INFORMATION memory{};
        void* const base = reinterpret_cast<void*>(entry->module.base);
        if (::VirtualQueryEx(process_, base, &memory, sizeof(memory)) == 0 || memory.Type != MEM_IMAGE || memory.AllocationBase != base ||
            utf8(mappedFile(process_, entry->module.base)) != entry->module.path) {
            gone.push_back(entry);
        }
    }
    if (gone.empty()) {
        return;
    }
    const std::unique_lock<std::shared_mutex> lock(mutex_);
    for (Entry* entry : gone) {
        entry->module.to = now;
        freeFrom_[entry->module.base] = now;
        loaded_.erase(entry->module.base);
    }
    generation_.fetch_add(1, std::memory_order_release);
}

std::vector<Module> LoadedModules::take() {
    std::vector<Module> modules;
    for (const std::unique_ptr<Entry>& entry : entries_) {
        modules.push_back(std::move(entry->module));
    }
    loaded_.clear();
    entries_.clear();   // the files can be written again
    generation_.fetch_add(1, std::memory_order_release);
    return modules;
}

const LoadedModules::Entry* StackWalker::moduleAt(std::uint64_t address) {
    const std::uint64_t generation = modules_.generation();
    if (last_ == nullptr || generation != generation_ || address - last_->module.base >= last_->module.size) {
        generation_ = generation;
        last_ = modules_.at(address);
    }
    return last_;
}

bool StackWalker::isCaller(std::uint64_t address) {
    const LoadedModules::Entry* module = moduleAt(address);
    return module != nullptr ? module->file && module->file->hasFunction(static_cast<std::uint32_t>(address - module->module.base))
                             : modules_.isMadeCode(address);
}

bool StackWalker::walk(CONTEXT context, const std::byte* copy, std::size_t size, std::vector<std::uint64_t>& frames) {
    frames.clear();
    const std::uint64_t stack = context.Rsp;
    while (context.Rip != 0) {
        if (frames.size() == kMostFrames) {
            return false;
        }
        frames.push_back(context.Rip);
        if (!step(context, copy, stack, size)) {
            return false;
        }
    }
    return true;
}

bool StackWalker::step(CONTEXT& context, const std::byte* copy, std::uint64_t stack, std::size_t size) {
    const auto holds = [&](std::uint64_t address) { return address >= stack && size >= 8 && address - stack <= size - 8 && address % 8 == 0; };
    const auto read = [&](std::uint64_t address) {
        std::uint64_t value = 0;
        std::memcpy(&value, copy + (address - stack), sizeof(value));
        return value;
    };
    if (!holds(context.Rsp)) {
        return false;
    }
    const std::uint64_t from = context.Rsp;
    const LoadedModules::Entry* module = moduleAt(context.Rip);
    if (module != nullptr && module->file && module->file->unwind(context, module->module.base, copy, stack, size)) {
        return context.Rsp > from && (context.Rip == 0 || moduleAt(context.Rip) != nullptr || modules_.isMadeCode(context.Rip));
    }
    if (module == nullptr && context.Rbp >= from && holds(context.Rbp) && holds(context.Rbp + 8) && isCaller(read(context.Rbp + 8))) {
        const std::uint64_t frame = context.Rbp;   // made while the program runs: with a frame pointer, or not to be read
        context.Rip = read(frame + 8);
        context.Rbp = read(frame);
        context.Rsp = frame + 16;
        return true;
    }
    // A function without unwind data calls nothing and has moved nothing: its caller is on top.
    context.Rip = read(from);
    context.Rsp = from + 8;
    return context.Rip == 0 || isCaller(context.Rip);
}

} // namespace profile
