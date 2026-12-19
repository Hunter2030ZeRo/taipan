#include "backend/llvm/incremental.hpp"
#include "taipan/support/diagnostic.hpp"

#include <llvm/ADT/StringExtras.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FileUtilities.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SHA256.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include <cstdlib>
#include <filesystem>
#include <map>
#include <algorithm>
#ifdef __linux__
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace taipan {

std::string emit_native_object(llvm::Module& module, llvm::TargetMachine& machine) {
    llvm::SmallVector<char, 0> bytes;
    llvm::raw_svector_ostream stream(bytes);
    llvm::legacy::PassManager passes;
    if (machine.addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile))
        throw DiagnosticError(DiagnosticKind::Internal, "target cannot emit object files", {});
    passes.run(module);
    return std::string(bytes.begin(), bytes.end());
}

namespace incremental {
namespace fs = std::filesystem;

std::string digest(std::string_view tag, std::string_view bytes) {
    llvm::SHA256 hash;
    hash.update(tag);
    hash.update(bytes);
    return llvm::toHex(hash.final(), true);
}

// Never take native code from a project-controlled build directory. A
// missing or unsafe user cache simply selects ordinary object emission.
fs::path cache_directory(bool freestanding) {
#ifdef __linux__
    fs::path root;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg) root = xdg;
    else if (const char* home = std::getenv("HOME"); home && *home) root = fs::path(home) / ".cache";
    struct stat exe{};
    if (!root.is_absolute() || ::stat("/proc/self/exe", &exe)) return {};
    const auto identity = std::string(LLVM_VERSION_STRING) + (freestanding ? "-free-" : "-host-")
        + std::to_string(exe.st_dev) + "-" + std::to_string(exe.st_ino) + "-"
        + std::to_string(exe.st_ctim.tv_sec) + "-" + std::to_string(exe.st_ctim.tv_nsec);
    const auto dir = root / "taipanc" / "objects-v1" / digest("compiler", identity);
    if (llvm::sys::fs::create_directories(dir.string(), true, llvm::sys::fs::owner_all)) return {};
    struct stat info{};
    if (::lstat(dir.c_str(), &info) || !S_ISDIR(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 0077)) return {};
    return dir;
#else
    (void)freestanding;
    return {};
#endif
}

// Entries consist of a SHA-256 checksum bound to the key and the payload.
// Atomic replacement allows independent compiler processes to fill the same key.
std::string Cache::read(const std::string& key) const {
    const auto path = dir / key;
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error))) return {};
    auto buffer = llvm::MemoryBuffer::getFile(path.string(), false, false);
    if (!buffer) return {};
    const auto data = (*buffer)->getBuffer();
    if (data.size() <= 64 || data.take_front(64) != digest(key, data.drop_front(64))) return {};
    return data.drop_front(64).str();
}

bool Cache::write(const std::string& key, std::string_view bytes) const {
    int fd = -1;
    llvm::SmallString<256> tmp;
    if (llvm::sys::fs::createUniqueFile((dir / ".tmp-%%%%%%%%").string(), fd, tmp,
                                        llvm::sys::fs::OF_None, 0600)) return false;
    llvm::FileRemover cleanup(tmp);
    llvm::raw_fd_ostream stream(fd, true);
    stream << digest(key, bytes) << bytes;
    stream.close();
    if (stream.has_error()) { stream.clear_error(); return false; }
    if (llvm::sys::fs::rename(tmp, (dir / key).string())) return false;
    cleanup.releaseFile();
    return true;
}

// Only closed scalar bodies are candidates. Rebind references to the current
// module's declarations, preserving the identity of every current call site.
// Perform all fallible checks before changing the destination.
bool restore_ir(llvm::Function& target, const Cache& cache, const std::string& key) {
    const auto bytes = cache.read(key);
    if (bytes.empty()) return false;
    auto& module = *target.getParent();
    auto parsed = llvm::parseBitcodeFile(llvm::MemoryBufferRef(bytes, "incremental"), module.getContext());
    if (!parsed) {
        llvm::consumeError(parsed.takeError());
        return false;
    }
    auto& unit = **parsed;
    auto* body = unit.getFunction(target.getName());
    if (!body || body->isDeclaration() || body->getFunctionType() != target.getFunctionType()
        || unit.getTargetTriple() != module.getTargetTriple() || unit.getDataLayout() != module.getDataLayout()
        || !unit.global_empty() || !unit.alias_empty() || !unit.ifunc_empty() || llvm::verifyModule(unit))
        return false;
    for (auto& fn : unit) {
        if (&fn == body) continue;
        if (!fn.isDeclaration()) return false;
        if (auto* current = module.getNamedValue(fn.getName()))
            if (!llvm::isa<llvm::Function>(current) || current->getValueType() != fn.getFunctionType()) return false;
    }
    for (auto& fn : llvm::make_early_inc_range(unit)) {
        if (&fn == body) continue;
        if (auto* current = module.getFunction(fn.getName())) fn.replaceAllUsesWith(current);
        else {
            fn.removeFromParent();
            module.getFunctionList().push_back(&fn);
        }
    }
    for (auto& arg : body->args()) arg.replaceAllUsesWith(target.getArg(arg.getArgNo()));
    body->replaceAllUsesWith(&target);
    target.splice(target.end(), body);
    return true;
}

}

namespace {
using incremental::Cache;
using incremental::cache_directory;
using incremental::digest;

// Each root owns its private data and any generated task callbacks. References
// to other public definitions become ABI declarations. Do not duplicate local
// storage or functions shared by multiple roots.
using Owners = std::map<const llvm::GlobalValue*, std::size_t>;

bool collect(const llvm::Constant& value, std::size_t root, Owners& owners);

bool collect_operands(const llvm::Function& function, std::size_t root, Owners& owners) {
    for (const auto& block : function) for (const auto& instruction : block)
        for (const auto& op : instruction.operands())
            if (const auto* c = llvm::dyn_cast<llvm::Constant>(op); c && !collect(*c, root, owners))
                return false;
    return true;
}

bool collect(const llvm::Constant& value, std::size_t root, Owners& owners) {
    if (const auto* global = llvm::dyn_cast<llvm::GlobalValue>(&value)) {
        if (!global->hasLocalLinkage()) return true;
        const auto [it, inserted] = owners.emplace(global, root);
        if (!inserted) return it->second == root;
        if (const auto* fn = llvm::dyn_cast<llvm::Function>(global))
            return collect_operands(*fn, root, owners);
    }
    for (const auto& op : value.operands())
        if (const auto* c = llvm::dyn_cast<llvm::Constant>(op); c && !collect(*c, root, owners)) return false;
    return true;
}

template<typename Select>
std::unique_ptr<llvm::Module> extract(const llvm::Module& source, Select selected) {
    llvm::ValueToValueMapTy mapping;
    auto unit = llvm::CloneModule(source, mapping, selected);
    // Unused declarations would make unrelated signature changes invalidate
    // this key. Keep declarations actually referenced by this unit.
    for (auto& value : llvm::make_early_inc_range(unit->global_values())) {
        if (!value.isDeclaration()) continue;
        value.removeDeadConstantUsers();
        if (value.use_empty()) value.eraseFromParent();
    }
    if (llvm::verifyModule(*unit))
        throw DiagnosticError(DiagnosticKind::Internal, "invalid incremental LLVM unit", {});
    return unit;
}

std::string bitcode(const llvm::Module& unit) {
    llvm::SmallVector<char, 0> bytes;
    llvm::raw_svector_ostream stream(bytes);
    llvm::WriteBitcodeToFile(unit, stream);
    return {bytes.begin(), bytes.end()};
}

// A module manifest is an ordered vector of fixed-size object keys. Stage
// reads locally so a missing entry never leaves a partial module in the link.
bool reuse_module(const Cache& cache, const std::string& key, std::size_t count,
                  std::vector<std::string>& objects) {
    const auto keys = cache.read(key);
    if (keys.size() != count * 64 || keys.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    std::vector<std::string> batch;
    for (std::size_t i = 0; i < count; ++i) {
        auto object = cache.read(keys.substr(i * 64, 64));
        if (object.empty()) return false;
        batch.push_back(std::move(object));
    }
    for (auto& object : batch) objects.push_back(std::move(object));
    return true;
}
}

bool emit_incremental(llvm::Module& module, llvm::TargetMachine& machine,
                      const std::vector<llvm::Function*>& functions, llvm::Function* entry,
                      IncrementalCodegen& stats, std::vector<std::string>& objects) {
    stats.status = "unsupported";
    if (functions.size() != stats.source_modules.size() || !module.alias_empty()
        || !module.ifunc_empty() || !module.getModuleInlineAsm().empty()) return false;
    Owners owners;
    std::map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < functions.size(); ++i) {
        if (!functions[i] || functions[i]->isDeclaration()) continue;
        owners.emplace(functions[i], i);
        groups[stats.source_modules[i]].push_back(i);
    }
    if (groups.empty()) return false;
    if (entry) owners.emplace(module.getFunction("main"), owners.at(entry));
    for (const auto& function : module) {
        if (function.isDeclaration()) continue;
        const auto it = owners.find(&function);
        if (it != owners.end() && !collect_operands(function, it->second, owners)) return false;
    }
    for (const auto& value : module.global_values())
        if (!value.isDeclaration() && (!owners.contains(&value) || value.hasComdat())) return false;
    const Cache cache{cache_directory(stats.freestanding)};
    if (cache.dir.empty()) { stats.status = "unavailable"; return false; }

    stats.status = "active";
    for (const auto& [source, roots] : groups) {
        // The single-source case already has a complete verified module.
        std::unique_ptr<llvm::Module> whole;
        if (groups.size() > 1) whole = extract(module, [&](const llvm::GlobalValue* value) {
            const auto it = owners.find(value);
            return it != owners.end() && stats.source_modules[it->second] == source;
        });
        const auto key = digest("module", bitcode(whole ? *whole : module));
        const bool hit = reuse_module(cache, key, roots.size(), objects);
        if (hit) {
            ++stats.module_hits;
            stats.function_hits += roots.size();
        } else ++stats.module_misses;
        std::string keys;
        bool complete = true;
        for (const auto root : roots) {
            // Repair a missing IR entry even on a native manifest hit.
            const bool save_ir = root < stats.ir_keys.size() && !stats.ir_keys[root].empty();
            if (hit && !save_ir) continue;
            auto part = whole && roots.size() == 1 ? std::move(whole) : extract(module, [&](const llvm::GlobalValue* value) {
                const auto it = owners.find(value);
                return it != owners.end() && it->second == root;
            });
            const auto ir = bitcode(*part);
            if (save_ir && !cache.write(stats.ir_keys[root], ir)) ++stats.write_errors;
            if (hit) continue;
            const auto object_key = digest("function", ir);
            auto bytes = cache.read(object_key);
            if (bytes.empty()) {
                ++stats.function_misses;
                bytes = emit_native_object(*part, machine);
                if (!cache.write(object_key, bytes)) { complete = false; ++stats.write_errors; }
            } else {
                ++stats.function_hits;
            }
            keys += object_key;
            objects.push_back(std::move(bytes));
        }
        if (!hit && complete && !cache.write(key, keys)) ++stats.write_errors;
    }
    return true;
}
}
