# Overlay for the builtin port, which builds from github.com/microsoft/onnxruntime. That repository
# has returned 404 since 2026-11-17; Microsoft's NuGet package is still published
# (docs/decisions/ocr-runtime.md). Delete this port once the source download works again.
vcpkg_download_distfile(ARCHIVE
    URLS "https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime/${VERSION}"
    FILENAME "microsoft.ml.onnxruntime.${VERSION}.nupkg.zip"
    SHA512 7e3d8ff6ce68dace4cbf0c1d0e2085e1faf05d425e77580b875c1bd22802527a276ebbdfa07326005b5a8fd6ad8186c17e5710b44dc543acc6bffb3be45404b1
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}" NO_REMOVE_ONE_LEVEL)

file(GLOB headers "${SOURCE_PATH}/build/native/include/*")
file(INSTALL ${headers} DESTINATION "${CURRENT_PACKAGES_DIR}/include/onnxruntime")

# The dylib's install name is @rpath/libonnxruntime.1.dylib. NuGet ships only a release build, so
# the debug layout gets the same binary.
foreach(dir IN ITEMS "lib" "debug/lib")
  file(INSTALL "${SOURCE_PATH}/runtimes/osx-arm64/native/libonnxruntime.dylib"
      DESTINATION "${CURRENT_PACKAGES_DIR}/${dir}" RENAME "libonnxruntime.1.dylib")
  file(CREATE_LINK "libonnxruntime.1.dylib" "${CURRENT_PACKAGES_DIR}/${dir}/libonnxruntime.dylib"
      SYMBOLIC)
endforeach()

# Same target name and include directory as the upstream CMake package.
file(WRITE "${CURRENT_PACKAGES_DIR}/share/onnxruntime/onnxruntimeConfig.cmake" [[
get_filename_component(_ort_prefix "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(NOT TARGET onnxruntime::onnxruntime)
  add_library(onnxruntime::onnxruntime SHARED IMPORTED)
  set_target_properties(onnxruntime::onnxruntime PROPERTIES
    IMPORTED_LOCATION "${_ort_prefix}/lib/libonnxruntime.1.dylib"
    IMPORTED_SONAME "@rpath/libonnxruntime.1.dylib"
    INTERFACE_INCLUDE_DIRECTORIES "${_ort_prefix}/include/onnxruntime")
endif()
unset(_ort_prefix)
]])
file(WRITE "${CURRENT_PACKAGES_DIR}/share/onnxruntime/onnxruntimeConfigVersion.cmake" "
set(PACKAGE_VERSION ${VERSION})
if(PACKAGE_FIND_VERSION VERSION_GREATER PACKAGE_VERSION)
  set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
  set(PACKAGE_VERSION_COMPATIBLE TRUE)
endif()
")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE" "${SOURCE_PATH}/ThirdPartyNotices.txt")
