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
epix_add_tests(render_f SERIAL)
