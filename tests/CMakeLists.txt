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
epix_add_tests(image)
epix_add_tests(window)
epix_add_tests(transform)
# The shader tests pump schedules from helper threads while waiting on asset loads, so
# they cannot share the machine with other GPU tests (see cmake/utils.cmake).
epix_add_tests(shader SERIAL)
epix_add_tests(mesh)
epix_add_tests(camera)
epix_add_tests(color)
epix_add_tests(sprite)
epix_add_tests(extract)
# Enable Step 1 render_f core tests (excluding view_relations until Step 2 views land):
epix_add_tests(render_f SERIAL EXCLUDE_REGEX "/view_relations\\.cpp$")
# Disabled until Step 2-3 land or dependent extensions are updated:
# epix_add_tests(render)
# epix_add_tests(core_graph)
# epix_add_tests(sprite_render)
# epix_add_tests(pbr SERIAL_FILES material_extract_tests.cpp)
# epix_add_tests(text INCLUDE_DIRS "${EPIX_ENGINE_SOURCE_DIR}/epix_engine/text/src")
# epix_add_tests(grid)
# epix_add_tests(grid_gpu)
