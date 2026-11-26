set(INPUT_SOURCE "${SOURCE_DIR}/native-generic.tp")
set(EXPECTED_OUTPUT "42\n")
set(WORK "${WORK}/generic-audit")
file(MAKE_DIRECTORY "${WORK}")
# Reuse the ELF/object/LLVM and allocation/sanitizer audit harness.
include("${SOURCE_DIR}/native-enum.cmake")
