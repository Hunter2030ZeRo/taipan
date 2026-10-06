# CMake generated Testfile for 
# Source directory: /home/entity27th/taipan/frontend
# Build directory: /home/entity27th/taipan/build/frontend
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("frontend_pipeline" "/home/entity27th/taipan/build/frontend/taipan_frontend_tests")
set_tests_properties("frontend_pipeline" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/frontend/CMakeLists.txt;30;add_test;/home/entity27th/taipan/frontend/CMakeLists.txt;0;")
add_test("frontend_consumer" "/usr/bin/cmake" "-DFRONTEND_SOURCE=/home/entity27th/taipan/frontend" "-DCONSUMER_BINARY=/home/entity27th/taipan/build/frontend/consumer-build" "-P" "/home/entity27th/taipan/frontend/tests/consumer.cmake")
set_tests_properties("frontend_consumer" PROPERTIES  _BACKTRACE_TRIPLES "/home/entity27th/taipan/frontend/CMakeLists.txt;31;add_test;/home/entity27th/taipan/frontend/CMakeLists.txt;0;")
