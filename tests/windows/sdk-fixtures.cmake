# Apply only to the upstream test executables in the Windows qualification build.
function(studio_configure_sdk_fixtures)
  if(NOT TARGET xlink_transport_vectors)
    return()
  endif()
  target_sources(xlink_transport_vectors PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/binary-pipes.c")
  # This case configures, builds and runs dozens of independent installed consumers.
  set_tests_properties(integration.installed-sdk DIRECTORY "${CMAKE_SOURCE_DIR}/tests"
                       PROPERTIES TIMEOUT 600)
endfunction()
cmake_language(DEFER CALL studio_configure_sdk_fixtures)
