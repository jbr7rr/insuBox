if(CONFIG_GOOGLETEST)
  # Do this here to avoid issues with the googletest module being
  # built or added when we don't need it.
  # googletest is fetched from the west.yml file.
  # Disable pthreads explicitly and propagate GTEST_HAS_PTHREAD=0 to consumers
  # so gtest/gmock and test translation units share the same ThreadLocal ABI.
  set(gtest_disable_pthreads ON CACHE BOOL "Disable pthreads in GoogleTest for Zephyr builds" FORCE)
  add_subdirectory("${PROJECT_SOURCE_DIR}/../googletest" "${CMAKE_CURRENT_BINARY_DIR}/googletest-build")
  target_compile_definitions(gtest PUBLIC GTEST_HAS_PTHREAD=0)
endif()
