# Linux .deb and .rpm packaging. From a configured build directory run
# `cpack -G DEB` or `cpack -G RPM`, or use scripts/build_packages.sh.

if(NOT UNIX OR APPLE)
    return()
endif()

file(STRINGS "${PROJECT_SOURCE_DIR}/src/config.hpp" biv_version_line REGEX "kAPP_VERSION")
if(NOT biv_version_line MATCHES "\"([0-9][0-9.]*)\"")
    message(FATAL_ERROR "Could not read kAPP_VERSION from src/config.hpp")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/config.hpp")

set(BIV_PACKAGE_MAINTAINER "Bowserinator" CACHE STRING "Maintainer field of the generated packages")

set(CPACK_PACKAGE_NAME "bowsers-image-viewer")
set(CPACK_PACKAGE_VERSION "${CMAKE_MATCH_1}")
set(CPACK_PACKAGE_VENDOR "Bowserinator")
set(CPACK_PACKAGE_CONTACT "${BIV_PACKAGE_MAINTAINER}")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/Bowserinator/bowsers-image-viewer")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Image and video viewer with channel analysis tools")
set(CPACK_PACKAGE_DESCRIPTION
    "Browse images, videos and archives with tabs and a thumbnail strip, and inspect pixel data with channel views and a histogram.")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_STRIP_FILES ON)
set(CPACK_VERBATIM_VARIABLES ON)
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};${CMAKE_PROJECT_NAME};${BIV_INSTALL_COMPONENT};/")

set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION "graphics")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)

set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE "WTFPL")
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
set(CPACK_RPM_DEBUGINFO_PACKAGE OFF)
set(CPACK_RPM_SPEC_MORE_DEFINE "%define _build_id_links none")

# Directories shared with the desktop environment belong to other packages.
set(biv_shared_dirs
    /usr/share/applications
    /usr/share/metainfo
    /usr/share/icons
    /usr/share/icons/hicolor)
foreach(size IN ITEMS 16 24 32 48 64 128 256 512)
    list(APPEND biv_shared_dirs
        /usr/share/icons/hicolor/${size}x${size}
        /usr/share/icons/hicolor/${size}x${size}/apps)
endforeach()
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION ${biv_shared_dirs})

include(CPack)
