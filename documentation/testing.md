# Test ownership

Place unit tests under the module that owns the API being tested, not under a
downstream renderer merely because the behavior was found during a render audit.
Use the existing `epix_add_tests` helper and link the owning module.

| Behavior under test | Directory | Target group |
| --- | --- | --- |
| Camera, projection, visibility, render-target values | `tests/camera` | `camera` |
| Window references | `tests/window` | `window` |
| Image data, samplers, ImagePlugin | `tests/image` | `image` |
| App extraction access and scheduling | `tests/app` | `app` |
| Cross-world entity sync and extract plugins | `tests/extract` | `extract` |
| Mesh assets and allocation | `tests/mesh` | `mesh` |
| Frame graph, phases, GPU assets and camera/window integration | `tests/render_f` | `render_f` |

Integration tests belong to the module implementing the integration. For example,
render-side camera extraction and window surface configuration stay in render;
standalone camera projection and window-reference tests do not. Split mixed tests
at that boundary without discarding assertions.

The current verification build is MSVC without C++ modules. Header test files
produce `tests_header_<group>_<filename>` targets. After adding or moving tests,
reconfigure CMake, build all affected test targets with `--parallel 4`, and run
them through CTest with `--output-on-failure`. Keep existing module-mode tests in
the corresponding owner directory; their relocation alone is not module-build
verification.

For rendering changes, also rebuild affected examples and inspect several frames
from each actual rendering window. Keep the example's original purpose; create a
dedicated example when new verification would change that purpose. Screenshot
stability or a uniform success color alone does not prove rendering correctness.
