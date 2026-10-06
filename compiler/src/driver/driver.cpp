#include "driver/driver.hpp"

#include <sstream>
#include <stdexcept>
#include <system_error>

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FileUtilities.h>
#include <llvm/Support/raw_ostream.h>

#include "backend/llvm/llvm.hpp"
#include "driver/linker.hpp"
#include "ir/tir.hpp"
#include "taipan/frontend.hpp"

namespace taipan {

std::string compile(std::string_view source, OutputKind output) {
  if (output == OutputKind::Executable)
    throw std::invalid_argument("use build_executable for executable output");
  const auto frontend = analyze_source(source);
  const auto tir = lower_tir(frontend.ast, frontend.semantics);
  const auto analysis = analyze_memory(tir);
  const auto plan = plan_memory(tir, analysis);
  const auto llvm = emit_llvm(tir, plan, output == OutputKind::Object);
  if (output == OutputKind::Check)
    return {};
  if (output == OutputKind::Llvm || output == OutputKind::Object)
    return llvm;
  std::ostringstream report;
  for (std::size_t i = 0; i < tir.functions.size(); ++i) {
    const auto &function = tir.functions[i];
    const auto &facts = analysis.functions.at(i);
    report << function.name << ": scalar Copy values; "
           << (facts.effects.may_allocate ? "runtime allocation possible\n"
                                          : "heap allocations: 0\n");
    report << "  effects: allocate=" << facts.effects.may_allocate
           << " suspend=" << facts.effects.may_suspend
           << " spawn=" << facts.effects.may_spawn << '\n';
    for (std::size_t j = 0; j < function.places.size(); ++j) {
      report << "  place " << j << " symbol " << function.places[j].symbol.value
             << ": register; last read: ";
      if (facts.places[j].last_read)
        report << *facts.places[j].last_read;
      else
        report << "unused";
      report << '\n';
    }
  }
  return report.str();
}

ElfLinkConfig native_elf_link_config() {
#ifdef TAIPAN_NATIVE_ELF_LINK
  return {
      "elf_x86_64",
      TAIPAN_HOST_DYNAMIC_LINKER,
      {TAIPAN_HOST_SCRT1, TAIPAN_HOST_CRTI, TAIPAN_HOST_CRTBEGIN},
      {std::filesystem::path(TAIPAN_HOST_LIBGCC).parent_path(),
       std::filesystem::path(TAIPAN_HOST_LIBC).parent_path()},
      {TAIPAN_RUNTIME_LIB, "-lgcc", "--as-needed", "-lgcc_s", "--no-as-needed",
       "-lc"},
      {TAIPAN_HOST_CRTEND, TAIPAN_HOST_CRTN},
  };
#else
  throw std::runtime_error(
      "native executable linking is not configured for this host");
#endif
}

LinkResult build_executable(std::string_view source,
                            const std::filesystem::path &output,
                            const ElfLinkConfig &config) {

  const auto object = compile(source, OutputKind::Object);

  llvm::SmallString<128> object_path;
  int object_fd = -1;
  if (const auto error = llvm::sys::fs::createTemporaryFile(
          "taipan", "o", object_fd, object_path))
    throw std::system_error(error, "cannot create temporary object file");
  llvm::FileRemover remove_object(object_path);
  {
    llvm::raw_fd_ostream file(object_fd, true);
    file.write(object.data(), object.size());
    file.close();
    if (file.has_error()) {
      const auto error = file.error();
      file.clear_error();
      throw std::system_error(error, "cannot write temporary object file");
    }
  }

  std::vector<std::string> arguments = {
      "ld.lld",
      "-m",
      config.emulation,
      "-pie",
      "--dynamic-linker",
      config.dynamic_linker.string(),
      "-o",
      output.string(),
  };

  for (const auto &path : config.startup_objs)
    arguments.push_back(path.string());

  arguments.push_back(object_path.str().str());

  for (const auto &path : config.lib_paths)
    arguments.push_back("-L" + path.string());

  for (const auto &argument : config.runtime_args)
    arguments.push_back(argument);

  for (const auto &path : config.termination_objs)
    arguments.push_back(path.string());

  std::vector<const char *> args;
  args.reserve(arguments.size());

  for (const auto &argument : arguments)
    args.push_back(argument.c_str());

  const auto result = link_elf(args);

  return {result.retCode, result.canRunAgain};
}

} // namespace taipan
