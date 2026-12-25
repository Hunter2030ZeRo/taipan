#include "driver/driver.hpp"
#include "driver/stages.hpp"
#include "driver/memory_report.hpp"
#include "driver/verify.hpp"

#include <algorithm>
#include <memory>
#include <sstream>
#include <chrono>
#include <iostream>
#include <thread>
#include <set>
#include <stdexcept>
#include <system_error>
#include <fstream>

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FileUtilities.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/FormatVariadic.h>
#ifdef TAIPAN_NATIVE_ELF_LINK
#include <link.h>
#endif

#include "backend/llvm/llvm.hpp"
#include "driver/linker.hpp"
#include "ir/tir.hpp"
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"

namespace taipan {
namespace {
using Clock = std::chrono::steady_clock;
struct CompileStats {
  IncrementalCodegen incremental;
  double frontend{}, tir{}, analysis{}, plan{}, backend{}, link{};
  unsigned limit{1}, analysis_threads{1}, codegen_units{1}, link_threads{1};
};
unsigned thread_limit(const CompileOptions& options) {
  if (options.threads > 256) throw std::invalid_argument("compiler thread limit must be at most 256");
  return options.threads ? options.threads : std::min(8U, std::max(1U, std::thread::hardware_concurrency()));
}
double elapsed(Clock::time_point& start) {
  const auto now = Clock::now();
  const auto ms = std::chrono::duration<double, std::milli>(now - start).count();
  start = now;
  return ms;
}
void report(const CompileStats& stats, const CompileOptions& options) {
  if (!options.time_report) return;
  std::cerr << "taipanc timings: " << llvm::formatv("{0}", llvm::json::Value(llvm::json::Object{
      {"incremental", stats.incremental.status},
      {"module_hits", stats.incremental.module_hits}, {"module_misses", stats.incremental.module_misses},
      {"function_hits", stats.incremental.function_hits}, {"function_misses", stats.incremental.function_misses},
      {"parse_hits", stats.incremental.parse_hits}, {"parse_misses", stats.incremental.parse_misses},
      {"semantic_hits", stats.incremental.semantic_hits}, {"tir_hits", stats.incremental.tir_hits},
      {"local_proof_hits", stats.incremental.proof_hits}, {"llvm_ir_hits", stats.incremental.ir_hits},
      {"ownership_hits", stats.incremental.ownership_hits}, {"ownership_misses", stats.incremental.ownership_misses},
      {"pointer_hits", stats.incremental.pointer_hits}, {"slice_hits", stats.incremental.slice_hits},
      {"lock_hits", stats.incremental.lock_hits},
      {"managed_proof_hits", stats.incremental.managed_proof_hits},
      {"buffer_lifetime_hits", stats.incremental.buffer_lifetime_hits}, {"execution_hits", stats.incremental.execution_hits},
      {"cache_write_errors", stats.incremental.write_errors},
      {"frontend_ms", stats.frontend}, {"tir_ms", stats.tir}, {"analysis_ms", stats.analysis},
      {"memory_plan_ms", stats.plan}, {"backend_ms", stats.backend}, {"link_ms", stats.link},
      {"thread_limit", stats.limit}, {"analysis_threads", stats.analysis_threads},
      {"codegen_units", stats.codegen_units}, {"link_threads", stats.link_threads}, {"thin_lto", options.thin_lto}})).str() << '\n';
}
}


static ModuleOptions module_options(const CompileOptions& options, std::vector<ModuleLookup>* trace = nullptr) {
  const auto path = options.source_path.empty() ? std::string{} : std::filesystem::weakly_canonical(options.source_path).string();
  return {path, file_module_resolver(path, options.module_paths, trace)};
}

namespace {
struct Target {
  std::string_view name, triple, emulation, provider;
};
constexpr Target targets[]{
    {"native", {}, {}, {}},
#ifdef TAIPAN_NATIVE_ELF_LINK
    {"x86_64-linux-gnu", {}, {}, {}},
#endif
#ifdef TAIPAN_CROSS_AARCH64
    {"aarch64-linux-gnu", "aarch64-unknown-linux-gnu", "aarch64linux", TAIPAN_CROSS_AARCH64},
#endif
#ifdef TAIPAN_CROSS_RISCV64
    {"riscv64-linux-gnu", "riscv64-unknown-linux-gnu", "elf64lriscv", TAIPAN_CROSS_RISCV64},
#endif
};

const Target& resolve_target(const CompileOptions& options) {
  std::string_view name = options.target;
  if (name == "x86_64-unknown-linux-gnu") name = "x86_64-linux-gnu";
  if (name == "riscv64gc-unknown-linux-gnu") name = "riscv64-linux-gnu";
  for (const auto& target : targets) {
    if (target.name != name && (target.triple.empty() || target.triple != name)) continue;
    if (!target.triple.empty() && (!options.includes.empty() || !options.defines.empty()
        || !options.library_paths.empty() || !options.libraries.empty() || !options.objects.empty()))
      throw DiagnosticError(DiagnosticKind::Semantic, "cross targets do not accept host libraries, objects or header options", {});
    return target;
  }
  throw DiagnosticError(DiagnosticKind::Semantic, "unsupported target '" + options.target + "'. Use --list-targets to see this build's targets", {});
}

ForeignResolver target_resolver(ImportSession& imports, const Target& target) {
  if (target.triple.empty()) return imports.resolver();
  return [](const AstImport& source) -> ForeignModule {
    throw DiagnosticError(DiagnosticKind::Semantic, "cross targets do not support C/C++ header imports", source.span);
  };
}
}

std::vector<std::string_view> supported_targets() {
  std::vector<std::string_view> result;
  for (const auto& target : targets) result.push_back(target.name);
  return result;
}

ElfLinkConfig target_elf_link_config(const CompileOptions& options) {
  const auto& target = resolve_target(options);
  if (target.triple.empty()) return native_elf_link_config();
  return {std::string(target.emulation), {}, {}, {}, {std::string(target.provider)}, {}};
}

static std::string compile_impl(std::string_view source, OutputKind output, std::string_view test,
                               const CompileOptions& options, bool* uses_cpp = nullptr,
                               std::vector<std::string>* partitions = nullptr, CompileStats* statistics = nullptr) {
  if (output == OutputKind::Executable)
    throw std::invalid_argument("use build_executable for executable output");
  CompileStats local_stats;
  auto& stats = statistics ? *statistics : local_stats;
  stats.limit = thread_limit(options);
  auto clock = Clock::now();
  ImportSession imports(options);
  const auto& target = resolve_target(options);
  StageCache stages(stats.incremental, partitions && !options.thin_lto && options.incremental.value_or(true),
                    false);
  auto modules = module_options(options);
  BodyReplay replay;
  stages.configure(modules, replay);
  const auto frontend = analyze_source(source, target_resolver(imports, target), modules, replay);
  stats.frontend = elapsed(clock);
  try {
  if (!options.output_path.empty()) for (const auto& file : frontend.sources.files) if (file.path != "<memory>") {
    std::error_code error;
    if (std::filesystem::equivalent(options.output_path, file.path, error))
      throw DiagnosticError(DiagnosticKind::Semantic, "output must not overwrite a source module: " + file.path, {});
  }
  if (!target.triple.empty()) {
    for (const auto& function : frontend.semantics.functions) {
      const auto& decl = frontend.ast.function(function.id);
      if (decl.foreign)
        throw DiagnosticError(DiagnosticKind::Semantic, "cross targets do not support foreign declarations", decl.span);
    }
  }
  if (uses_cpp) *uses_cpp = imports.uses_cpp();
  const bool verifying = output == OutputKind::Verify;
  std::vector<AstFunctionId> contracts;
  if (verifying || !test.empty()) {
    for (const auto& [id, symbol] : frontend.semantics.contract_results) {
      const auto& fn = frontend.ast.function(id);
      if (frontend.sources.primary(fn.span) && (test.empty() || fn.name == test)) contracts.push_back(id);
    }
  }
  if (!verifying && !test.empty()) {
    bool found = false;
    for (const auto& function : frontend.semantics.functions)
      if (function.test && frontend.ast.function(function.id).name == test) found = true;
    if (!found) throw DiagnosticError(DiagnosticKind::Semantic, "unknown test: " + std::string(test), {});
  }
  // Adapters have no source body or persistent cache entry.
  const auto tir = contracts.empty() ? stages.lower(frontend)
      : lower_tir(frontend.ast, frontend.semantics, {}, contracts);
  stats.tir = elapsed(clock);
  const auto analysis = stages.analyze(tir, {stats.limit, &stats.analysis_threads});
  stats.analysis = elapsed(clock);
  const auto plan = contracts.empty() ? stages.plan(tir, analysis) : plan_memory(tir, analysis);
  if (verifying) return verify_contracts(tir, contracts.size(), options.verification_json, frontend.sources);
  stats.plan = elapsed(clock);
  for (const auto span : plan.automatic_task_joins) {
    const auto location = frontend.sources.locate(span);
    std::cerr << location.path << ':' << location.line << ':' << location.column
              << ": warning: Task may be automatically joined at scope exit, which can block. "
                 "Call .join() on the task handle to choose when to wait.\n";
  }
  const auto bridges = output == OutputKind::Object || output == OutputKind::Llvm ? imports.compile_bridges() : std::vector<std::string>{};
  // Group current definitions by source, including specializations.
  IncrementalCodegen* incremental = nullptr;
  if (contracts.empty() && partitions && options.incremental.value_or(tir.functions.size() > 1)) {
    if (options.thin_lto) stats.incremental.status = "thin-lto";
    else if (!bridges.empty()) stats.incremental.status = "foreign-bridge";
    else {
      incremental = &stats.incremental;
      const auto& files = frontend.sources.files;
      for (const auto& function : tir.functions) {
        const auto start = frontend.ast.function(function.id).span.start;
        const auto end = std::ranges::upper_bound(files, start, {}, &SourceFile::base);
        incremental->source_modules.push_back(end - files.begin());
      }
    }
  }
  const auto entry = contracts.empty() ? (test.empty() ? std::string_view("main") : test)
                                       : std::string_view(tir.functions.back().name);
  const auto llvm = emit_llvm(tir, plan, output == OutputKind::Object, entry, bridges,
      {options.thin_lto, stats.limit, &stats.codegen_units, target.triple, incremental}, partitions);
  stats.backend = elapsed(clock);
  if (!statistics) report(stats, options);
  if (output == OutputKind::Check)
    return {};
  if (output == OutputKind::Llvm || output == OutputKind::Object)
    return llvm;
  if (output == OutputKind::MemoryJson)
    return memory_report_json(frontend, tir, analysis, plan);
  std::ostringstream report;
    report << "libmemprove binding initialization: "
           << (has_verified_initialization_rules() ? "native C++ certificate check (Lean-verified rules)" : "native C++ certificate check (Lean verification not run at build time)")
           << "; general physical heap ownership is not yet formalized\n";
    report << "libmemprove resource carrier availability: checked across CFG edges and RAII cleanup points\n";
    report << "libmemprove TIR value definition certificate: checked for every operand and CFG edge\n";
    report << "libmemprove execution lifetime certificate: checked Task joins and Executor closure\n";
    report << "libmemprove release guard: last-alias rule checked; allocation identity and lowering remain trusted\n";
    report << "libmemprove array identity certificate: checked reaching versions and stable backing roots\n";
    report << "libmemprove managed identity certificate: checked field origins, alias/liveness facts and call summaries\n";
    report << "libmemprove physical Buffer lifetime: checked inputs, returns, receivers, Task captures and @resource fields where certified\n";
  for (std::size_t i = 0; i < tir.functions.size(); ++i) {
    const auto &function = tir.functions[i];
    const auto &facts = analysis.functions.at(i);
    if (function.foreign) {
      report << function.name << ": unsafe foreign call; pointer arguments may be written/captured; return may alias inputs; "
             << (facts.effects.may_allocate ? "allocation unknown\n" : "trusted @no_alloc declaration\n");
      for (std::size_t j = 0; j < function.foreign_contracts.size(); ++j) {
        const auto& contract = function.foreign_contracts[j];
        if (contract.access == ForeignAccess::Unknown && !contract.noescape) continue;
        report << "  trusted parameter " << j << ": "
               << (contract.access == ForeignAccess::Read ? "reads" : contract.access == ForeignAccess::Write ? "writes" : contract.access == ForeignAccess::ReadWrite ? "read_write" : "access unknown")
               << (contract.noescape ? "; noescape" : "; capture unknown") << '\n';
      }
      continue;
    }
    if (facts.buffer_writes_checked)
      report << function.name << ": Box/Vec/Buffer write permissions checked: " << facts.buffer_writes_checked << '\n';
    report << function.name << ": scalar/aggregate values and inferred Box/Vec/Buffer/str/Slice lifetimes; "
           << (facts.effects.may_allocate ? "runtime allocation possible\n"
                                          : "heap allocations: 0\n");
    if (const auto& certificate = plan.functions[i].managed_identity) {
      for (const auto& loan : certificate->summary.lock_borrows) {
        report << "  lock parameter " << loan.lock;
        for (auto field : loan.lock_path) report << '.' << field;
        report << " row";
        for (auto field : loan.field) report << '.' << field;
        report << " borrows Slice from parameter " << loan.source;
        for (auto field : loan.path) report << '.' << field;
        report << '\n';
      }
      std::size_t outputs = 0, reads = 0, writes = 0;
      for (const auto& [output, dependencies] : certificate->summary.outputs) { (void)output; outputs += dependencies.size(); }
      for (const auto& paths : certificate->summary.accesses) reads += paths.size();
      for (const auto& paths : certificate->summary.writes) writes += paths.size();
      report << "  managed summary: return dependencies=" << outputs << "; accessed parameter leaves=" << reads
             << "; written parameter leaves=" << writes << '\n';
    }
    const auto& identity = plan.functions[i].managed_identity;
    for (std::size_t site = 0; site < function.values.size(); ++site) {
      if (const auto* op = std::get_if<TirBuiltinCall>(&function.values[site].kind); identity && op) {
        const auto& boxes = identity->boxes;
        if (op->builtin == BuiltinId::VecRead && boxes.pins.contains(op->arguments.front().value))
          report << "  Vec value " << site << " borrows native resources from value " << op->arguments.front().value << '\n';
        else if (storage_action(op->builtin) == StorageAction::StoreElement && boxes.moves.contains(site))
          report << "  Vec store " << site << " takes ownership of native resources\n";
        else if (boxes.moves.contains(site))
          report << "  Box value " << site << (op->builtin == BuiltinId::BoxCreate
              ? " takes ownership of payload\n" : " transfers payload from local owner\n");
        else if (op->builtin == BuiltinId::BoxGet && boxes.pins.contains(op->arguments.front().value))
          report << "  Box value " << site << " borrows payload; retaining owner value "
                 << op->arguments.front().value << " until frame cleanup\n";
      }
      if (const auto* op = std::get_if<TirBuiltinCall>(&function.values[site].kind);
          op && (op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite)) {
        const auto owner = function.values.at(op->arguments.front().value).type;
        report << "  lock " << tir.types.name(owner) << " at value " << site
               << (op->builtin == BuiltinId::SyncWrite ? " exclusive write" :
                   managed::exclusive_lock(tir.types, function.values[site].type, false) ? " exclusive read" : " shared read")
               << "; unlock checked on every exit\n";
      }
      if (const auto& cert = plan.functions[i].managed_identity; cert && cert->lock_transfers.contains(site)) {
        const auto& op = std::get<TirBuiltinCall>(function.values[site].kind);
        const auto payload = function.values.at(op.arguments.back().value).type;
        report << "  protected " << tir.types.name(payload) << " at value " << site
               << (op.builtin == BuiltinId::SyncCreate ? " moved into lock without copying; owned until replacement or last lock release"
                   : op.builtin == BuiltinId::SyncReplace ? " replaces payload without copying; previous views expire within guard"
                                                          : " borrow ends before unlock") << '\n';
      }
      if (const auto* join = std::get_if<TirTaskJoin>(&function.values[site].kind)) {
        report << "  explicit join of Task " << join->task.value << " at value " << site
               << " -> " << tir.types.name(function.values[site].type) << "; releases this Task's captures\n";
        continue;
      }
      const auto* task = std::get_if<TirTaskCreate>(&function.values[site].kind);
      if (!task) continue;
      const auto& target = tir.functions.at(task->function.value);
      const auto& identity = plan.functions.at(task->function.value).managed_identity;
      for (std::size_t arg = 0; arg < task->arguments.size(); ++arg) {
        const auto type = target.parameters[arg];
        if (!tir.types.is_resource(type)) continue;
        report << "  Task " << site << " -> " << target.name << " argument " << arg
               << " (" << tir.types.name(type) << ") retained until join";
        if (identity) for (const auto& path : identity->summary.accesses.at(arg)) {
          const auto leaf = managed::leaf_type(tir.types, type, path);
          report << (tir.types.is_lock(leaf) ? "; synchronized access to " :
                     managed::exclusive_capture(tir.types, leaf) ? "; exclusive loan of " : "; shared read of ")
                 << tir.types.name(leaf);
          for (const auto field : path) report << '.' << field;
        }
        report << '\n';
      }
    }
    std::size_t accesses = 0;
    for (const auto& value : function.values) {
      const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
      if (op && (op->builtin == BuiltinId::BufferRead || op->builtin == BuiltinId::BufferWrite)) ++accesses;
    }
    if (accesses) {
      const auto& bounds = plan.functions[i].buffer_bounds;
      const auto direct = bounds ? bounds->direct.size() : 0;
      report << "  Buffer bounds: proven=" << direct << "; runtime checks=" << accesses - direct << '\n';
    }
    if (const auto& physical = plan.functions[i].buffer_lifetime) {
      std::size_t states = 0, direct = 0, skip = 0, guarded = 0;
      for (const auto& block : physical->incoming) states += block.size();
      for (const auto& block : physical->drops)
        for (const auto& drop : block) {
          direct += drop.action == BufferRelease::Direct;
          skip += drop.action == BufferRelease::Skip;
          guarded += drop.action == BufferRelease::Guarded;
        }
      report << "  physical Buffer certificate: carriers=" << physical->slots << "; entry partitions=" << states
             << "; direct releases=" << direct << "; skipped releases=" << skip << "; guarded releases=" << guarded << '\n';
      std::size_t borrowed = 0, fresh = 0;
      for (const auto& row : physical->returns) {
        std::set<std::uint16_t> distinct(row.begin(), row.end());
        for (auto label : distinct) {
          if (label <= physical->inputs.size()) ++borrowed;
          else ++fresh;
        }
      }
      report << "  ownership transfer: borrowed=" << borrowed << "; fresh=" << fresh
             << "; joint outcomes=" << physical->returns.size() << "; pinned inputs=" << physical->inputs.size() << '\n';
      for (const auto& row : physical->returns) {
        if (row.empty()) continue;
        report << "    outcome:";
        for (std::size_t j = 0; j < row.size(); ++j) {
          const auto& output_field = physical->outputs[j];
          report << (output_field.receiver ? " self" : " result");
          for (auto field : output_field.path) report << '.' << field;
          if (row[j] <= physical->inputs.size()) {
            const auto& input = physical->inputs[row[j] - 1];
            report << " <- parameter " << input.place;
            for (auto field : input.path) report << '.' << field;
          } else report << " <- fresh #" << row[j] - physical->inputs.size();
        }
        report << '\n';
      }
    } else if (std::any_of(function.places.begin(), function.places.end(), [&](const auto& place) { return tir.types.has_mutable_resource(place.type); })
        || std::any_of(function.values.begin(), function.values.end(), [&](const auto& value) { return tir.types.has_mutable_resource(value.type); })) {
      report << "  physical Buffer certificate: not certified (unsupported operation, dependency or analysis budget); guarded RAII\n";
    }
    report << "  effects: allocate=" << facts.effects.may_allocate
           << " suspend=" << facts.effects.may_suspend
           << " spawn=" << facts.effects.may_spawn << '\n';
    for (std::size_t block = 0; block < plan.functions[i].cleanups.size(); ++block)
      for (const auto& cleanup : plan.functions[i].cleanups[block]) {
        report << "  RAII cleanup: block " << block << " before instruction " << cleanup.before_instruction << "; values:";
        for (const auto id : cleanup.values)
          if (!identity || !identity->boxes.pins.contains(id.value)) report << ' ' << id.value;
        report << "; bindings:";
        for (const auto id : cleanup.places) report << ' ' << id.value;
        if (!cleanup.tasks.empty()) {
          report << "; guarded join before release:";
          for (const auto id : cleanup.tasks) report << ' ' << id.value;
        }
        report << "; retained aliases excluded\n";
      }
    if (tir.types.get(function.return_type).kind == TypeKind::Slice) {
      report << "  Slice return borrows parameter(s):";
      for (const auto parameter : facts.slice_return_parameters) report << ' ' << parameter;
      report << "; caller lifetime required; no RC\n";
    }
    for (const auto& dependency : facts.resource_returns) {
      report << "  " << (dependency.receiver ? "receiver resource" : "resource return") << " field";
      for (const auto field : dependency.result_fields) report << '.' << field;
      report << " aliases parameter " << dependency.parameter << " field";
      for (const auto field : dependency.parameter_fields) report << '.' << field;
      report << "; inferred lifetime; shared cleanup responsibility; no RC\n";
    }
    std::set<std::size_t> backing_versions;
    std::size_t shared_views = 0, isolated_views = 0;
    for (const auto& value : function.values) if (const auto* view = std::get_if<TirSlice>(&value.kind);
        view && tir.types.get(function.values[view->object.value].type).kind == TypeKind::Array) {
      if (const auto root = facts.array_backings.at(view->object.value)) { backing_versions.insert(*root); ++shared_views; }
      else ++isolated_views;
    }
    if (shared_views || isolated_views)
      report << "  Array-to-Slice storage: version-backed views=" << shared_views << "; backing groups=" << backing_versions.size()
             << "; isolated views=" << isolated_views << "; updates may still copy aggregates\n";
    for (std::size_t j = 0; j < function.places.size(); ++j) {
      const bool addressed = facts.places[j].address_taken;
      report << "  place " << j << " symbol " << function.places[j].symbol.value
             << (addressed ? ": addressable stack storage; last read: "
                 : tir.types.is_vec(function.places[j].type) ? ": Vec handle; growable heap storage; last read: "
                 : function.places[j].type == tir.types.buffer() ? ": Buffer handle; payload: owned heap; last read: "
                 : function.places[j].type == tir.types.string() ? ": str handle; payload: static or owned heap; last read: "
                 : tir.types.get(function.places[j].type).resource ? ": external resource; automatic release; last read: "
                 : tir.types.get(function.places[j].type).kind == TypeKind::Struct && tir.types.is_resource(function.places[j].type) ? ": managed struct; field-wise resource cleanup; last read: "
                 : tir.types.get(function.places[j].type).kind == TypeKind::Slice ? ": read-only Slice view; borrowed backing; last read: "
                 : tir.types.get(function.places[j].type).kind == TypeKind::Array ? ": array aggregate; dynamic indexing may materialize stack storage; last read: "
                 : tir.types.is_resource(function.places[j].type) ? ": tagged value carrier; active string payloads: static or owned heap; last read: " : ": register; last read: ");
      if (facts.places[j].last_read)
        report << *facts.places[j].last_read;
      else
        report << "unused";
      report << "; binding: "
             << (facts.places[j].mutability == BindingMutability::Mutable ? "mutable" : "immutable")
             << "; initial-value group: " << facts.places[j].initial_value_group.value << '\n';
      if (tir.types.is_storage(function.places[j].type)) {
        report << "    non-Copy; read-reference sources:";
        for (const auto alias : facts.places[j].aliases) report << ' ' << alias.value;
        report << "; cleanup: replacement/block exit/function exit; no RC\n";
      }
      if (function.places[j].type == tir.types.string())
        report << "    immutable contents; cleanup: replacement/block exit/function exit; borrowed inputs and returned payload excluded; static payloads retained; no RC\n";
      else if (const auto releaser = tir.types.get(function.places[j].type).releaser)
        report << "    releaser: " << tir.functions.at(releaser->value).name << "; binding aliases retained; borrowed inputs/returned resources excluded; cleanup: replacement/block exit/function exit; no RC\n";
      else if (tir.types.is_sum(function.places[j].type) && tir.types.is_resource(function.places[j].type))
        report << "    active variant only; immutable string contents; aliased payloads retained; cleanup: replacement/block exit/function exit; borrowed inputs and returned payloads excluded; no RC\n";
    }
  }
  return report.str();
  } catch (DiagnosticError& error) { frontend.sources.annotate(error); throw; }
}

std::string compile(std::string_view source, OutputKind output, std::string_view test, const CompileOptions& options) {
  return compile_impl(source, output, test, options);
}

ElfLinkConfig native_elf_link_config() {
#ifdef TAIPAN_NATIVE_ELF_LINK
  return {
      "elf_x86_64",
      TAIPAN_HOST_DYNAMIC_LINKER,
      {TAIPAN_HOST_SCRT1, TAIPAN_HOST_CRTI, TAIPAN_HOST_CRTBEGIN},
      {std::filesystem::path(TAIPAN_HOST_LIBGCC).parent_path(),
       std::filesystem::path(TAIPAN_HOST_LIBC).parent_path()},
      {TAIPAN_RUNTIME_LIB, "--as-needed", "-lpthread", TAIPAN_ICU_UC_LIB, TAIPAN_ICU_DATA_LIB,
#ifdef TAIPAN_HOST_LIBM
       TAIPAN_HOST_LIBM,
#else
       "-lm",
#endif
       "--no-as-needed",
       "-lgcc", "--as-needed", "-lgcc_s", "--no-as-needed",
       "-lc"},
      {TAIPAN_HOST_CRTEND, TAIPAN_HOST_CRTN},
  };
#else
  throw std::runtime_error(
      "native executable linking is not configured for this host");
#endif
}

std::string native_build_inputs(std::string_view source, const CompileOptions& options) {
  const auto& target = resolve_target(options);
  const auto config = target_elf_link_config(options);
  llvm::json::Array files;
  ImportSession imports(options);
  llvm::json::Array modules;
  std::vector<ModuleLookup> lookups;
  bool entrypoint = false;
  bool cacheable = options.libraries.empty() && options.library_paths.empty();
  if (!source.empty()) {
    SourceMap sources;
    Ast ast;
    try { ast = resolve_modules(source, target_resolver(imports, target), module_options(options, &lookups), sources); }
    catch (DiagnosticError& error) { sources.annotate(error); throw; }
    for (const auto& file : sources.files) if (file.path != "<memory>") { files.push_back(file.path); modules.push_back(file.path); }
    for (const auto& function : ast.functions()) if (!function.owner && function.name == "main" && sources.primary(function.span)) entrypoint = true;
    for (const auto& path : imports.inputs()) files.push_back(path);
  }
  for (const auto& path : options.objects) {
    files.push_back(std::filesystem::canonical(path).string());
    std::ifstream input(path, std::ios::binary);
    char magic[8]{};
    input.read(magic, sizeof(magic));
    const std::string_view bytes(magic, sizeof(magic));
    // Thin archives and linker scripts can refer to additional, unreported files.
    if (!bytes.starts_with("\x7f" "ELF") && bytes != "!<arch>\n" && !bytes.starts_with("BC\xc0\xde")) cacheable = false;
  }
#if !defined(TAIPAN_HOST_LIBM)
  // The fallback -lm search cannot record an exact library path for Hiss.
  if (target.triple.empty()) cacheable = false;
#endif
#if defined(TAIPAN_HOST_LIBSTDCXX) && defined(TAIPAN_HOST_LIBM)
  if (target.triple.empty()) {
    files.push_back(TAIPAN_HOST_LIBSTDCXX);
  }
#endif
  for (const auto &path : config.startup_objs) files.push_back(path.string());
  for (const auto &path : config.termination_objs) files.push_back(path.string());
  for (const auto &argument : config.runtime_args)
    if (std::filesystem::path(argument).is_absolute()) files.push_back(argument);
  if (!config.dynamic_linker.empty()) files.push_back(config.dynamic_linker.string());
#ifdef TAIPAN_NATIVE_ELF_LINK
  if (target.triple.empty()) {
    files.push_back(TAIPAN_HOST_LIBGCC);
    files.push_back(TAIPAN_HOST_LIBC);
#ifdef TAIPAN_HOST_LIBC_SHARED
    files.push_back(TAIPAN_HOST_LIBC_SHARED);
#endif
#ifdef TAIPAN_HOST_LIBC_NONSHARED
    files.push_back(TAIPAN_HOST_LIBC_NONSHARED);
#endif
#ifdef TAIPAN_HOST_LIBGCC_SHARED
    files.push_back(TAIPAN_HOST_LIBGCC_SHARED);
#endif
#ifdef TAIPAN_HOST_LIBGCC_SCRIPT
    files.push_back(TAIPAN_HOST_LIBGCC_SCRIPT);
#endif
  }
  dl_iterate_phdr([](dl_phdr_info *info, std::size_t, void *data) {
    const std::filesystem::path path(info->dlpi_name);
    if (path.is_absolute()) static_cast<llvm::json::Array *>(data)->push_back(path.string());
    return 0;
  }, &files);
#endif
  // Header search and explicit link objects need fresh discovery. Omit
  // the graph unless all module lookups (including misses) are replayable.
  llvm::json::Object result{
      {"version", 1}, {"incremental", true}, {"cacheable", cacheable}, {"target", std::string(target.name)},
      {"entrypoint", entrypoint}, {"modules", std::move(modules)},
      {"files", std::move(files)}};
  if (cacheable && !source.empty() && imports.inputs().empty() && options.objects.empty()) {
    llvm::json::Array probes;
    for (const auto& lookup : lookups)
      probes.push_back(llvm::json::Object{{"importer", lookup.importer}, {"candidate", lookup.candidate},
                                          {"resolved", lookup.resolved}});
    result["module_graph"] = llvm::json::Object{{"version", 1}, {"lookups", std::move(probes)}};
  }
  return llvm::formatv("{0}\n", llvm::json::Value(std::move(result))).str();
}

LinkResult build_executable(std::string_view source,
                            const std::filesystem::path &output,
                            const ElfLinkConfig &config, std::string_view test, const CompileOptions& options) {

  const auto& target = resolve_target(options);
  if (!target.triple.empty() && config.emulation != target.emulation)
    throw DiagnosticError(DiagnosticKind::Semantic, "ELF configuration does not match the selected target", {});
  bool uses_cpp = false;
  auto configured = options;
  configured.output_path = output;
  CompileStats stats;
  std::vector<std::string> partitions;
  auto object = compile_impl(source, OutputKind::Object, test, configured, &uses_cpp, &partitions, &stats);
  if (partitions.empty()) partitions.push_back(std::move(object));
  std::vector<std::string> object_paths;
  std::vector<std::unique_ptr<llvm::FileRemover>> removers;
  for (const auto& bytes : partitions) {
    llvm::SmallString<128> path;
    int descriptor = -1;
    if (const auto error = llvm::sys::fs::createTemporaryFile("taipan", options.thin_lto ? "bc" : "o", descriptor, path))
      throw std::system_error(error, "cannot create temporary object file");
    removers.push_back(std::make_unique<llvm::FileRemover>(path));
    llvm::raw_fd_ostream file(descriptor, true);
    file.write(bytes.data(), bytes.size());
    file.close();
    if (file.has_error()) {
      const auto error = file.error(); file.clear_error();
      throw std::system_error(error, "cannot write temporary object file");
    }
    object_paths.push_back(path.str().str());
  }
  stats.link_threads = std::min(stats.limit, std::max(1U, stats.codegen_units + static_cast<unsigned>(options.objects.size())));
  auto link_clock = Clock::now();

  std::vector<std::string> arguments = {"ld.lld", "-m", config.emulation, "-o", output.string()};
  if (!target.triple.empty()) {
    arguments.insert(arguments.end(), {"-static", "--entry=_start", "--undefined=main",
        "--no-undefined", "--gc-sections", "--no-relax"});
  } else {
    arguments.insert(arguments.end(), {"-pie", "--eh-frame-hdr", "--dynamic-linker", config.dynamic_linker.string()});
  }

  arguments.push_back("--threads=" + std::to_string(stats.link_threads));
  if (options.thin_lto) {
    if (target.name == "riscv64-linux-gnu")
      arguments.push_back("--mllvm=-mattr=+m,+a,+f,+d,+c");
    arguments.push_back("--thinlto-jobs=" + std::to_string(stats.link_threads));
    arguments.push_back("--lto-O2");
  }
  for (const auto &path : config.startup_objs)
    arguments.push_back(path.string());

  for (const auto& path : object_paths) arguments.push_back(path);
  for (const auto& path : options.objects) arguments.push_back(std::filesystem::absolute(path).string());

  for (const auto& path : options.library_paths) arguments.push_back("-L" + path);
  for (const auto &path : config.lib_paths)
    arguments.push_back("-L" + path.string());
  for (const auto& library : options.libraries) arguments.push_back("-l" + library);
  if (uses_cpp) {
#if defined(TAIPAN_HOST_LIBSTDCXX) && defined(TAIPAN_HOST_LIBM)
    arguments.push_back(TAIPAN_HOST_LIBSTDCXX);
#else
    throw std::runtime_error("C++ runtime linking is not configured for this host");
#endif
  }

  for (const auto &argument : config.runtime_args)
    arguments.push_back(argument);

  for (const auto &path : config.termination_objs)
    arguments.push_back(path.string());

  std::vector<const char *> args;
  args.reserve(arguments.size());

  for (const auto &argument : arguments)
    args.push_back(argument.c_str());

  const auto result = link_elf(args);
  stats.link = elapsed(link_clock);
  report(stats, options);

  return {result.retCode, result.canRunAgain};
}

} // namespace taipan
