# Kiwi is not in vcpkg (D-7, docs/decisions/D-07-kiwi.md). GitHub's archives leave out git
# submodules, so the ones the library needs are fetched at the commits v0.25.0 pins.
vcpkg_from_github(OUT_SOURCE_PATH SOURCE_PATH
    REPO bab2min/Kiwi
    REF "v${VERSION}"
    SHA512 7f0777fd54eb10e7b7c7954a5eae8b853aecd840ca834a53a19df05e8e794bae7832a230338c0df8b35596236014b366ccd7558b3b59463684d332834ff5fff9
    HEAD_REF main
)

function(kiwi_submodule name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "GITLAB" "REPO;REF;SHA512" "")
  if(arg_GITLAB)
    vcpkg_from_gitlab(OUT_SOURCE_PATH path GITLAB_URL https://gitlab.com
        REPO "${arg_REPO}" REF "${arg_REF}" SHA512 "${arg_SHA512}")
  else()
    vcpkg_from_github(OUT_SOURCE_PATH path REPO "${arg_REPO}" REF "${arg_REF}" SHA512 "${arg_SHA512}")
  endif()
  file(REMOVE_RECURSE "${SOURCE_PATH}/third_party/${name}")
  file(COPY "${path}/" DESTINATION "${SOURCE_PATH}/third_party/${name}")
endfunction()

kiwi_submodule(mimalloc REPO microsoft/mimalloc REF fbd8b99c2b828428947d70fdc046bb55609be93e
    SHA512 cf4d7c5294d2747357d0cbdb129ead9724e59e4baa6bf763eafb0b70b60517830fb3f0e967d7df69931cb8511c16cf5f2896722bad1d5c27fa67cb11dd97606e)
kiwi_submodule(cpp-btree REPO bab2min/cpp-btree REF 226ce3aed24702bef1b03dba4b3cb55bc0bf31dd
    SHA512 24afac7a077898129e92b9a189050434903b079f3c2d98c113477b188aa92594228b77f6176ee79d93becedfe772afbf82e4e66840bb0d4600254b5c715a493b)
kiwi_submodule(cpuinfo REPO pytorch/cpuinfo REF 05dd959fa26c7e68fa229495a35f55e06a3b9655
    SHA512 5069c4d65656a5e572295ac1467702f38179ab9a25ca86ec6f6e6678a753abe66c315f3016bd68d80ee27e74b4f5ba6bffe44f653bf82c7a1888d69115d74997)
kiwi_submodule(json REPO nlohmann/json REF 55f93686c01528224f448c19128836e7df245f72
    SHA512 9d4a665eb8c2e1e15b9964b9d70b166ae701f633897e0e9f06ab2e5762d64c7366cac4b32e63a6febb64717985d048c8dce118413405dec0fb5845041b9174e5)
kiwi_submodule(streamvbyte REPO fast-pack/streamvbyte REF 862c2e7a4c39717b5a6e590c8a784bcd7924b20b
    SHA512 65c736343e74e4d1e1108f06367f979f59a8649003dc4b6bcb1f670bff9ab093a05be6c4cb3c47139f85d45fe0f9de1c7dc0d4cc4a1f3dbceb5d9b274739351e)
kiwi_submodule(eigen GITLAB REPO libeigen/eigen REF 3147391d946bb4b6c68edd901f2add6ac1f31f8c
    SHA512 c16161558323c340bf48d18bb28e78f45a505ea0d9579ef746c78c5513b84af92db6435dd839573cc27c8558de83ad7c25b5d57e1b74677f3022c0dc4f6d3765)

# A debug Kiwi (unoptimized Eigen) is too slow to load the model in tests, and only the C API is
# used, so no C++ types cross the library boundary: the debug layout gets the release build.
set(VCPKG_BUILD_TYPE release)
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DKIWI_BUILD_DYNAMIC=OFF
        -DKIWI_BUILD_CLI=OFF
        -DKIWI_BUILD_EVALUATOR=OFF
        -DKIWI_BUILD_MODEL_BUILDER=OFF
        -DKIWI_BUILD_TEST=OFF
)
# Only the library target: Kiwi's install rules would also install cpuinfo's and streamvbyte's.
vcpkg_cmake_build(TARGET kiwi_static)

file(INSTALL "${SOURCE_PATH}/include/kiwi" DESTINATION "${CURRENT_PACKAGES_DIR}/include")
foreach(dir IN ITEMS "lib" "debug/lib")
  file(INSTALL "${CURRENT_BUILDTREES_DIR}/${TARGET_TRIPLET}-rel/libkiwi_static.a"
      DESTINATION "${CURRENT_PACKAGES_DIR}/${dir}" RENAME "libkiwi.a")
endforeach()

file(WRITE "${CURRENT_PACKAGES_DIR}/share/kiwi/kiwiConfig.cmake" [[
get_filename_component(_kiwi_prefix "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(NOT TARGET kiwi::kiwi)
  add_library(kiwi::kiwi STATIC IMPORTED)
  set_target_properties(kiwi::kiwi PROPERTIES
    IMPORTED_LOCATION "${_kiwi_prefix}/lib/libkiwi.a"
    INTERFACE_INCLUDE_DIRECTORIES "${_kiwi_prefix}/include")
endif()
unset(_kiwi_prefix)
]])
file(WRITE "${CURRENT_PACKAGES_DIR}/share/kiwi/kiwiConfigVersion.cmake" "
set(PACKAGE_VERSION ${VERSION})
if(PACKAGE_FIND_VERSION VERSION_GREATER PACKAGE_VERSION)
  set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
  set(PACKAGE_VERSION_COMPATIBLE TRUE)
endif()
")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE" "${SOURCE_PATH}/NOTICE")
