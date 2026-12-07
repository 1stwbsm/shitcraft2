# third_party/glad — vendored GL 4.6 core loader (generated). Owner: engine-core.
# Compiled with relaxed warnings; never add -Werror here.
add_library(glad STATIC src/gl.c)
target_include_directories(glad SYSTEM PUBLIC include)
set_target_properties(glad PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
if(MSVC)
  target_compile_options(glad PRIVATE /W0)
else()
  target_compile_options(glad PRIVATE -w)
endif()
target_link_libraries(glad PUBLIC ${CMAKE_DL_LIBS})
