file(MAKE_DIRECTORY "${WORK}/with spaces")
set(ENV{XDG_CACHE_HOME} "${WORK}/user-cache")
set(source "${WORK}/with spaces/source ; special.tp")
set(output "${WORK}/with spaces/program ; special")
file(WRITE "${source}" [=[@test
@no_alloc
def arithmetic() -> None:
    assert(2 + 3 == 5)
@test
def resource() -> None:
    b: Buffer = Buffer(1)
    b.write(0, 42)
    assert(b.read(0) == 42)
def main() -> None:
    print("normal-main")
]=])
execute_process(COMMAND "${HISS}" build --compiler "${COMPILER}" "${source}" -o "${output}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0 OR NOT EXISTS "${output}")
    message(FATAL_ERROR "hiss build: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" run --compiler "${COMPILER}" "${source}" -o "${output}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0 OR NOT printed STREQUAL "normal-main\n")
    message(FATAL_ERROR "hiss run: ${status}: ${printed}: ${errors}")
endif()
if(NOT errors MATCHES "FRESH ")
    message(FATAL_ERROR "hiss run did not reuse successful build: ${errors}")
endif()
set(batch "${WORK}/batch")
file(REMOVE_RECURSE "${batch}")
file(MAKE_DIRECTORY "${batch}")
file(WRITE "${batch}/a.tp" "def main() -> None:\n    print(\"first\")\n")
file(WRITE "${batch}/b.tp" "def main() -> None:\n    print(\"second\")\n")
execute_process(COMMAND "${HISS}" build --compiler "${COMPILER}" --jobs 2 "${batch}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT EXISTS "${batch}/a" OR NOT EXISTS "${batch}/b")
    message(FATAL_ERROR "parallel batch build failed: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" build --compiler "${COMPILER}" --jobs 2 "${batch}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 30)
string(REGEX MATCHALL "FRESH " reused "${errors}")
list(LENGTH reused fresh_count)
if(NOT status EQUAL 0 OR NOT fresh_count EQUAL 2 OR errors MATCHES "BUILD ")
    message(FATAL_ERROR "batch build missed cache: ${status}: ${errors}")
endif()
file(WRITE "${batch}/b.tp" "def main() -> None:\n    print(\"changed\")\n")
execute_process(COMMAND "${HISS}" build --compiler "${COMPILER}" --jobs 2 "${batch}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 30)
string(REGEX MATCHALL "BUILD " rebuilt "${errors}")
list(LENGTH rebuilt build_count)
if(NOT status EQUAL 0 OR NOT build_count EQUAL 1 OR NOT errors MATCHES "FRESH ")
    message(FATAL_ERROR "incremental build rebuilt wrong targets: ${status}: ${errors}")
endif()
execute_process(COMMAND "${batch}/a" RESULT_VARIABLE status OUTPUT_VARIABLE printed)
if(NOT status EQUAL 0 OR NOT printed STREQUAL "first\n")
    message(FATAL_ERROR "cached ELF changed behavior")
endif()
execute_process(COMMAND "${batch}/b" RESULT_VARIABLE status OUTPUT_VARIABLE printed)
if(NOT status EQUAL 0 OR NOT printed STREQUAL "changed\n")
    message(FATAL_ERROR "rebuilt ELF did not reflect source change")
endif()
execute_process(COMMAND "${HISS}" build --compiler "${COMPILER}" --jobs 2 --rebuild "${batch}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 30)
string(REGEX MATCHALL "BUILD " rebuilt "${errors}")
list(LENGTH rebuilt build_count)
if(NOT status EQUAL 0 OR NOT build_count EQUAL 2)
    message(FATAL_ERROR "forced rebuild failed: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" check --compiler "${COMPILER}" "${source}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "hiss check: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" explain --compiler "${COMPILER}" "${source}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0 OR NOT printed MATCHES "libmemprove binding initialization" OR NOT printed MATCHES "RAII cleanup")
    message(FATAL_ERROR "hiss explain: ${status}: ${printed}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}" --jobs 2 "${source}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT printed MATCHES "2 passed; 0 failed" OR printed MATCHES "normal-main")
    message(FATAL_ERROR "hiss test: ${status}: ${printed}: ${errors}")
endif()
file(APPEND "${source}" "@test\ndef fails() -> None:\n    assert(False)\n")
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}" --jobs 2 "${source}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 1 OR NOT printed MATCHES "2 passed; 1 failed" OR NOT errors MATCHES "assertion failed at source byte")
    message(FATAL_ERROR "hiss failing test: ${status}: ${printed}: ${errors}")
endif()
set(invalid "${WORK}/invalid.tp")
file(WRITE "${invalid}" "def main() -> None:\n    missing()\n")
execute_process(COMMAND "${HISS}" run --compiler "${COMPILER}" "${invalid}" -o "${output}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(status EQUAL 0 OR printed MATCHES "normal-main" OR NOT errors MATCHES "unknown function")
    message(FATAL_ERROR "failed build ran stale program: ${status}: ${printed}: ${errors}")
endif()
set(dirty "${WORK}/dirty.tp")
file(WRITE "${dirty}" [=[# keep comment
def f( a:i32,_ignored:i32 )->i32:
  unused:i32=1
  print("# keep string\n") # inline
  return a
]=])
file(SHA256 "${dirty}" original_hash)
execute_process(COMMAND "${HISS}" fmt --tools "${TOOLS}" --check "${dirty}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 10)
file(SHA256 "${dirty}" checked_hash)
string(FIND "${printed}" "+def f(a: i32, _ignored: i32) -> i32:" format_change)
if(NOT status EQUAL 1 OR NOT original_hash STREQUAL checked_hash OR NOT printed MATCHES "needs formatting" OR format_change LESS 0)
    message(FATAL_ERROR "fmt --check wrote source or returned wrong result: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" fmt --tools "${TOOLS}" "${dirty}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "fmt failed: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" fmt --tools "${TOOLS}" --check "${dirty}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "fmt not idempotent: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" lint --tools "${TOOLS}" "${dirty}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
string(FIND "${errors}" "warning[TP1001]: unused local: unused" unused_warning)
if(NOT status EQUAL 0 OR unused_warning LESS 0 OR errors MATCHES "_ignored")
    message(FATAL_ERROR "lint warnings wrong: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" lint --tools "${TOOLS}" --deny-warnings "${dirty}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 1)
    message(FATAL_ERROR "lint --deny-warnings: ${status}: ${errors}")
endif()
set(loop "${WORK}/loop.tp")
file(WRITE "${loop}" "@test\ndef endless() -> None:\n    while True:\n        continue\n")
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}" --timeout 1 "${loop}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 1 OR NOT errors MATCHES "timed out" OR NOT printed MATCHES "0 passed; 1 failed")
    message(FATAL_ERROR "test timeout: ${status}: ${printed}: ${errors}")
endif()
set(no_tests "${WORK}/no-tests.tp")
file(WRITE "${no_tests}" "def main() -> None:\n    return\n")
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}" "${no_tests}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 1 OR NOT errors MATCHES "no @test functions")
    message(FATAL_ERROR "empty test suite accepted: ${status}: ${errors}")
endif()
set(bad_format "${WORK}/bad-format.tp")
file(WRITE "${bad_format}" "def main() -> None:\n    print(\"unfinished)\n")
file(SHA256 "${bad_format}" original_hash)
execute_process(COMMAND "${HISS}" fmt --tools "${TOOLS}" "${bad_format}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
file(SHA256 "${bad_format}" checked_hash)
if(NOT status EQUAL 1 OR NOT original_hash STREQUAL checked_hash)
    message(FATAL_ERROR "fmt changed invalid source: ${status}: ${errors}")
endif()
set(run_failure "${WORK}/run-failure.tp")
file(WRITE "${run_failure}" "def main() -> None:\n    assert(False)\n")
execute_process(COMMAND "${HISS}" run --compiler "${COMPILER}" "${run_failure}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 1 OR NOT errors MATCHES "assertion failed")
    message(FATAL_ERROR "run lost program failure status: ${status}: ${errors}")
endif()

# The input set stays the same when the two module aliases swap targets.
set(graph "${WORK}/module-graph")
file(REMOVE_RECURSE "${graph}")
file(MAKE_DIRECTORY "${graph}/lib")
file(WRITE "${graph}/main.tp" "import left\nimport right\ndef main() -> None:\n    print(left.value() - right.value())\n")
file(WRITE "${graph}/one.tp" "def value() -> i32:\n    return 1\n")
file(WRITE "${graph}/two.tp" "def value() -> i32:\n    return 2\n")
function(check_graph left right expected)
    file(REMOVE "${graph}/lib/left.tp" "${graph}/lib/right.tp")
    file(CREATE_LINK "${graph}/${left}.tp" "${graph}/lib/left.tp" SYMBOLIC)
    file(CREATE_LINK "${graph}/${right}.tp" "${graph}/lib/right.tp" SYMBOLIC)
    execute_process(COMMAND "${HISS}" run --compiler "${COMPILER}" --module-path "${graph}/lib"
        "${graph}/main.tp" --explain-cache
        RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
    if(NOT status EQUAL 0 OR NOT printed STREQUAL "${expected}\n")
        message(FATAL_ERROR "module graph: ${status}: ${printed}: ${errors}")
    endif()
endfunction()
check_graph(one two -1)
check_graph(one two -1)
check_graph(two one 1)
# A new candidate in the source directory takes priority over --module-path.
file(WRITE "${graph}/left.tp" "def value() -> i32:\n    return 10\n")
check_graph(two one 9)

# Exercise discovery from a subdirectory using the real compiler and tools.
set(project "${WORK}/project dir")
file(MAKE_DIRECTORY "${project}/src" "${project}/lib")
file(WRITE "${project}/Hiss.toml" [=[[project]
name = "demo"
[build]
module-paths = ["lib"]
threads = 2
[profile.small]
threads = 1
[lint]
deny-warnings = true
allow = ["TP1001"]
]=])
file(WRITE "${project}/lib/number.tp" "def get() -> u32:\n    return 42\n")
file(WRITE "${project}/src/main.tp" [=[import number
def read(data: Buffer, index: i64) -> u32:
    return data.read(index)
def main() -> None:
    data: Buffer = Buffer(1)
    data.write(0, 42)
    assert(number.get() == 42)
    saved: Buffer = data
    unused: i64 = 2
    print(read(saved, 0))
]=])
execute_process(COMMAND "${HISS}" run --profile small --compiler "${COMPILER}"
    WORKING_DIRECTORY "${project}/src" RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT printed STREQUAL "42\n" OR NOT EXISTS "${project}/build/small/demo")
    message(FATAL_ERROR "project run: ${status}: ${printed}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" build --profile small --compiler "${COMPILER}" --explain-cache
    WORKING_DIRECTORY "${project}/src" RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT errors MATCHES "FRESH ")
    message(FATAL_ERROR "profile cache reuse: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" explain --json --function main --compiler "${COMPILER}"
    WORKING_DIRECTORY "${project}" RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "memory JSON: ${status}: ${printed}: ${errors}")
endif()
string(JSON count LENGTH "${printed}" 0 functions)
string(JSON name GET "${printed}" 0 functions 0 bindings 1 name)
string(JSON alias GET "${printed}" 0 functions 0 bindings 1 aliases 0)
string(JSON bounds GET "${printed}" 0 functions 0 decisions 0 bounds)
if(NOT count EQUAL 1 OR NOT name STREQUAL "saved" OR NOT alias EQUAL 0 OR NOT bounds STREQUAL "proven")
    message(FATAL_ERROR "filtered memory plan: ${printed}")
endif()
execute_process(COMMAND "${HISS}" explain --summary --function read --compiler "${COMPILER}"
    WORKING_DIRECTORY "${project}" RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0 OR NOT printed MATCHES "L3:[0-9]+  Buffer.read needs a runtime bounds check" OR printed MATCHES "saved:")
    message(FATAL_ERROR "memory summary: ${status}: ${printed}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" lint --tools "${TOOLS}" WORKING_DIRECTORY "${project}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 15)
if(NOT status EQUAL 0 OR errors MATCHES "TP1001")
    message(FATAL_ERROR "project lint allow: ${status}: ${errors}")
endif()
file(APPEND "${project}/src/main.tp" "    saved = saved\n")
execute_process(COMMAND "${HISS}" lint --tools "${TOOLS}" WORKING_DIRECTORY "${project}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 15)
if(NOT status EQUAL 1 OR NOT errors MATCHES "TP1003")
    message(FATAL_ERROR "project lint deny: ${status}: ${errors}")
endif()
file(WRITE "${project}/lib/number.tp" "def get() -> u32:\n    return missing\n")
execute_process(COMMAND "${HISS}" check --compiler "${COMPILER}" WORKING_DIRECTORY "${project}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 15)
if(NOT status EQUAL 1 OR NOT errors MATCHES "number.tp:2:12: error" OR NOT errors MATCHES "return missing" OR NOT errors MATCHES "help:")
    message(FATAL_ERROR "imported diagnostic: ${status}: ${errors}")
endif()

# Start from the generated project, including its actual profile and @test.
set(starter "${WORK}/new project")
file(REMOVE_RECURSE "${starter}")
execute_process(COMMAND "${HISS}" new "${starter}" --name hello
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "hiss new: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" run --profile release --compiler "${COMPILER}"
    WORKING_DIRECTORY "${starter}" RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT printed STREQUAL "Hello, world!\n" OR NOT EXISTS "${starter}/build/release/hello")
    message(FATAL_ERROR "running new project: ${status}: ${printed}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}"
    WORKING_DIRECTORY "${starter}" RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT printed MATCHES "1 passed; 0 failed")
    message(FATAL_ERROR "testing new project: ${status}: ${printed}: ${errors}")
endif()
set(existing "${WORK}/existing")
file(REMOVE_RECURSE "${existing}")
file(MAKE_DIRECTORY "${existing}")
file(WRITE "${existing}/main.tp" "def main() -> None:\n    print(42)\n")
execute_process(COMMAND "${HISS}" init WORKING_DIRECTORY "${existing}"
    RESULT_VARIABLE status ERROR_VARIABLE errors TIMEOUT 10)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "hiss init: ${status}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" run --compiler "${COMPILER}" WORKING_DIRECTORY "${existing}"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 0 OR NOT printed STREQUAL "42\n")
    message(FATAL_ERROR "running initialized project: ${status}: ${printed}: ${errors}")
endif()

# Unit tests and generated cases share discovery but each property compiles once.
set(properties "${WORK}/with spaces/properties.tp")
file(WRITE "${properties}" [=[@test
def unit() -> None:
    assert(True)

@property
def roundtrip(xs: Vec[i16], x: i16, flag: bool) -> None:
    n: auto = len(xs)
    xs.append(x)
    assert(xs.pop() == x)
    if flag:
        assert(len(xs) == n)

@property
def limit(n: i32) -> None:
    assert(n < 42)

def main() -> None:
    assert(False)
]=])
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}"
    "${properties}" --cases 12 --seed 9 --jobs 2
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
if(NOT status EQUAL 1 OR NOT printed MATCHES "2 passed; 1 failed" OR NOT printed MATCHES "12 cases, seed 9"
    OR NOT errors MATCHES "counterexample \\[42\\]" OR NOT errors MATCHES "Taipan assertion failed")
    message(FATAL_ERROR "property generation and reduction: ${status}: ${printed}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}"
    "${properties}" --function limit --replay "[42]"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 1 OR NOT errors MATCHES "Taipan assertion failed" OR NOT printed MATCHES "0 passed; 1 failed")
    message(FATAL_ERROR "property failure replay: ${status}: ${printed}: ${errors}")
endif()
execute_process(COMMAND "${HISS}" test --compiler "${COMPILER}" --tools "${TOOLS}"
    "${properties}" --property --function roundtrip --replay "[[-32768,0,32767],-2,true]"
    RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 20)
if(NOT status EQUAL 0 OR NOT printed MATCHES "1 passed; 0 failed")
    message(FATAL_ERROR "property vector replay: ${status}: ${printed}: ${errors}")
endif()

# A single definition supplies both the executable property and the proof obligation.
set(contracts "${WORK}/with spaces/contracts.tp")
file(WRITE "${contracts}" [=[@requires(lo <= hi)
@ensures(result >= lo and result <= hi)
def midpoint(lo: u32, hi: u32) -> u32:
    return lo + (hi - lo) // 2

@property
@requires(x != 0 and 5 // x >= 0)
@ensures(result >= 0)
def quotient(x: i8) -> i8:
    return 5 // x

@requires(len(xs) > 0)
@ensures(result > 0)
def length(xs: Vec[i16]) -> i64:
    return len(xs)

@requires(x >= 0)
@ensures(result >= x)
def buggy(x: i32) -> i32:
    return x - 1

@requires(a <= b)
@ensures(result >= a and result <= b)
def overflow(a: u32, b: u32) -> u32:
    return (a + b) // 2

def helper(x: i8) -> i8:
    if x < 0:
        return -x
    return x

@requires(x != -128)
@ensures(result == abs(x))
def magnitude(x: i8) -> i8:
    return helper(x)

@ensures(result == x)
def negative(x: i64) -> i64:
    if x == -9223372036854775808:
        return 5
    return x

@requires(x < 0)
def empty(x: u8) -> None:
    return

@requires(x > 0)
def loop(x: i32) -> i32:
    while x > 0:
        x = x - 1
    return x
]=])
function(contract_check command name expected pattern)
    execute_process(COMMAND "${HISS}" "${command}" --compiler "${COMPILER}" --tools "${TOOLS}"
        "${contracts}" --function "${name}" ${ARGN}
        RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
    set(report "${printed}${errors}")
    if(NOT status EQUAL expected OR NOT report MATCHES "${pattern}")
        message(FATAL_ERROR "contract ${command} ${name}: ${status}: ${report}")
    endif()
    set(contract_output "${report}" PARENT_SCOPE)
endfunction()

contract_check(test midpoint 0 "16 cases, seed 9, [0-9]+ discarded" --cases 16 --seed 9)
contract_check(test quotient 0 "1 passed" --cases 10 --seed 9)
contract_check(test length 0 "1 passed" --replay "[[3]]")
contract_check(test buggy 1 "counterexample \\[0\\]" --cases 4 --seed 9)
contract_check(test buggy 1 "does not satisfy @requires" --replay "[-1]")
contract_check(test empty 1 "insufficient inputs" --cases 1 --seed 9)
contract_check(verify missing 1 "no matching contracts")
function(contract_json name expected verdict)
    execute_process(COMMAND "${HISS}" verify --json --compiler "${COMPILER}" --tools "${TOOLS}"
        "${contracts}" --function "${name}"
        RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors TIMEOUT 30)
    string(JSON actual GET "${printed}" 0 contracts 0 status)
    string(JSON target GET "${printed}" 0 contracts 0 name)
    if(NOT status EQUAL expected OR NOT actual STREQUAL verdict OR NOT target STREQUAL name)
        message(FATAL_ERROR "verification JSON for ${name}: ${status} ${printed} ${errors}")
    endif()
    if(name STREQUAL "negative")
        string(JSON example GET "${printed}" 0 contracts 0 counterexample)
        if(NOT example STREQUAL "[-9223372036854775808]")
            message(FATAL_ERROR "lost counterexample precision: ${printed}")
        endif()
    endif()
endfunction()

if(HAS_Z3)
    contract_json(midpoint 0 PROVED)
    contract_json(negative 1 FAILED)
    contract_json(empty 1 EMPTY)
    contract_json(loop 1 UNKNOWN)
    contract_check(verify midpoint 0 "PROVED midpoint")
    contract_check(verify quotient 0 "PROVED quotient")
    contract_check(verify buggy 1 "FAILED buggy .*@ensures failed")
    contract_check(verify magnitude 0 "PROVED magnitude")
    contract_check(verify negative 1 "counterexample \\[-9223372036854775808\\]")
    contract_check(verify empty 1 "EMPTY empty")
    contract_check(verify loop 1 "UNKNOWN loop")
    contract_check(verify length 1 "UNKNOWN length")
    contract_check(verify overflow 1 "FAILED overflow .*integer overflow")
    string(REGEX MATCH "\\[[0-9]+,[0-9]+\\]" example "${contract_output}")
    contract_check(test overflow 1 "Taipan integer error: .*overflow" --replay "${example}")
else()
    contract_json(midpoint 1 UNKNOWN)
    contract_check(verify midpoint 1 "UNKNOWN midpoint .*Z3")
endif()
