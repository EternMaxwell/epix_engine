# Test executables — one per test source file, all linking the single
# epix_engine library. Each group directory holds a header/ (and, with
# EPIX_CXX_MODULE=ON, a module/) variant.

epix_add_tests(utils)
epix_add_tests(math)
epix_add_tests(task)
epix_add_tests(ecs)
epix_add_tests(app)
epix_add_tests(assets)
epix_add_tests(time)
# These tests use the render target introduced by the F shell.
if(EPIX_ENABLE_TEST)
  _epix_add_group_executables(image TEST EXCLUDE_REGEX "/sampler_border_gpu_tests[.]cpp$"
    LINK_LIBS GTest::gtest_main ${EPIX_ENGINE_TARGET})
  _epix_add_group_executables(shader TEST SERIAL EXCLUDE_REGEX "/shader_specialization_tests[.]cpp$"
    LINK_LIBS GTest::gtest_main ${EPIX_ENGINE_TARGET})
  _epix_add_group_executables(mesh TEST EXCLUDE_REGEX "/module/module_test[.]cpp$"
    LINK_LIBS GTest::gtest_main ${EPIX_ENGINE_TARGET})
endif()
epix_add_tests(window)
epix_add_tests(transform)
epix_add_tests(camera)
epix_add_tests(color)
epix_add_tests(sprite)
epix_add_tests(extract)
