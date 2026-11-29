include(FetchContent)

# Original MikkTSpace reference used by Bevy's default Rust implementation.
# Keep the immutable archive and its license intact; no native-GPU dependency.
FetchContent_Declare(mikktspace
  URL https://codeload.github.com/mmikk/MikkTSpace/tar.gz/3e895b49d05ea07e4c2133156cfa94369e19e409
  URL_HASH SHA256=aeba65ddee85a679133d510d71d00b108f603752f90b15b9ecf7777033f6e351
)
FetchContent_MakeAvailable(mikktspace)
add_library(epix_mikktspace STATIC "${mikktspace_SOURCE_DIR}/mikktspace.c")
target_include_directories(epix_mikktspace PUBLIC "${mikktspace_SOURCE_DIR}")
set_target_properties(epix_mikktspace PROPERTIES POSITION_INDEPENDENT_CODE ON)
