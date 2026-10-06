# CMake generated Testfile for 
# Source directory: /home/entity27th/taipan
# Build directory: /home/entity27th/taipan/build
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("scalar_pipeline" "/home/entity27th/taipan/build/taipan_scalar_tests")
set_tests_properties("scalar_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/CMakeLists.txt;28;add_test;/home/entity27th/taipan/CMakeLists.txt;0;")
add_test("native_pipeline" "/usr/bin/cmake" "-DCOMPILER=/home/entity27th/taipan/build/compiler/taipanc" "-DCLANG=/usr/bin/clang" "-DSOURCE=/home/entity27th/taipan/tests/native-scalar.tp" "-DPRINT_SOURCE=/home/entity27th/taipan/tests/native-print.tp" "-DRUNTIME=/home/entity27th/taipan/build/runtime/libtaipan_runtime.a" "-DWORK=/home/entity27th/taipan/build" "-DEMBEDDED_LINK=TRUE" "-P" "/home/entity27th/taipan/tests/native.cmake")
set_tests_properties("native_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/CMakeLists.txt;30;add_test;/home/entity27th/taipan/CMakeLists.txt;0;")
add_test("branch_pipeline" "/home/entity27th/taipan/build/taipan_branch_tests")
set_tests_properties("branch_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/CMakeLists.txt;41;add_test;/home/entity27th/taipan/CMakeLists.txt;0;")
add_test("native_branch_pipeline" "/usr/bin/cmake" "-DCOMPILER=/home/entity27th/taipan/build/compiler/taipanc" "-DCORE_TEST=/home/entity27th/taipan/build/taipan_branch_tests" "-DPHI_DRIVER=/home/entity27th/taipan/tests/native-branch-phi.c" "-DCLANG=/usr/bin/clang" "-DSOURCE=/home/entity27th/taipan/tests/native-branch.tp" "-DRUNTIME=/home/entity27th/taipan/build/runtime/libtaipan_runtime.a" "-DWORK=/home/entity27th/taipan/build" "-DEMBEDDED_LINK=TRUE" "-P" "/home/entity27th/taipan/tests/native-branch.cmake")
set_tests_properties("native_branch_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/CMakeLists.txt;42;add_test;/home/entity27th/taipan/CMakeLists.txt;0;")
add_test("none_pipeline" "/home/entity27th/taipan/build/taipan_none_tests")
set_tests_properties("none_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/CMakeLists.txt;54;add_test;/home/entity27th/taipan/CMakeLists.txt;0;")
add_test("native_none_pipeline" "/usr/bin/cmake" "-DCOMPILER=/home/entity27th/taipan/build/compiler/taipanc" "-DCLANG=/usr/bin/clang" "-DSOURCE=/home/entity27th/taipan/tests/native-none.tp" "-DRUNTIME=/home/entity27th/taipan/build/runtime/libtaipan_runtime.a" "-DWORK=/home/entity27th/taipan/build" "-DEMBEDDED_LINK=TRUE" "-P" "/home/entity27th/taipan/tests/native-none.cmake")
set_tests_properties("native_none_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/CMakeLists.txt;55;add_test;/home/entity27th/taipan/CMakeLists.txt;0;")
subdirs("frontend")
subdirs("runtime")
subdirs("compiler")
