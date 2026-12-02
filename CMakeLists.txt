cmake_minimum_required(VERSION 3.16)
project(txrd2 C)

# The C code in generated/ is produced from YOUR copy of the game's ELF by
# tools/recomp.py (see build_windows.bat).  It is not part of the repository.
file(GLOB GENERATED_SRC CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/generated/*.c)
if(NOT GENERATED_SRC)
  message(FATAL_ERROR "generated/*.c not found. Run build_windows.bat (or: python tools/recomp.py <SLUS_213.94>) first.")
endif()

file(GLOB RUNTIME_SRC CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/src/*.c)
add_executable(txrd2 runtime/host/main.c ${RUNTIME_SRC} ${GENERATED_SRC})
target_include_directories(txrd2 PRIVATE runtime/include generated)
set_property(TARGET txrd2 PROPERTY C_STANDARD 11)

if(MSVC)
  # ~36 MB of generated C: build in parallel, no warnings, keep optimisation modest so it finishes
  target_compile_options(txrd2 PRIVATE /MP /W0 /bigobj /O1 /D_CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(txrd2 PRIVATE -O1 -w)
  target_link_libraries(txrd2 PRIVATE m)
endif()
