###########################################################################
#   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  #
#                                                                         #
#   This file is part of LuxRender.                                       #
#                                                                         #
#   LuxRender is free software; you can redistribute it and/or modify     #
#   it under the terms of the GNU General Public License as published by  #
#   the Free Software Foundation; either version 3 of the License, or     #
#   any later version.                                                    #
#                                                                         #
#   LuxRender is distributed in the hope that it will be useful,          #
#   but WITHOUT ANY WARRANTY; without even the implied warranty of        #
#   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the          #
#   GNU General Public License for more details.                          #
#                                                                         #
#   You should have received a copy of the GNU General Public License     #
#   along with this program. If not, see <http://www.gnu.org/licenses/>   #
#                                                                         #
#   This project is based on PBRT; see <http://www.pbrt.org>              #
###########################################################################

MESSAGE(STATUS "CMAKE VERSION DETECTED " ${CMAKE_VERSION})
cmake_minimum_required(VERSION 3.25)

###################################
# Set the compiler and build type #
###################################

include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/CompilerSetup.cmake)

##################
# Set up folders #
##################

# Fall back to ext/build for standalone config.
if(NOT DEFINED BUILD_DIR)
	set(BUILD_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../ext/build)
endif()

# This points to <build dir>/pfx/lib.
set(LIB_DIR ${BUILD_DIR}/lib)

# This points to <build dir>/pfx/include.
set(INC_DIR ${BUILD_DIR}/include)

#####################
# Setup the project #
#####################

PROJECT(lux2)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Enables ctest for lux2 check executables.
enable_testing()

#####################
# Find Dependencies #
#####################

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Dependencies.cmake)

######################
# Set compiler flags #
######################

# LUX_MARCH_FLAGS / LUX_PACKET_WIDTH.
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/HostISA.cmake)

# GCC miscompiles Enoki raw_coeff_ without -fno-strict-aliasing.
string(APPEND CMAKE_CXX_FLAGS_RELEASE " ${LUX_MARCH_FLAGS} -O3 -g -gdwarf-4 -fno-omit-frame-pointer -ftree-vectorize -funroll-loops -fno-strict-aliasing")
string(APPEND CMAKE_CXX_FLAGS_DEBUG " ${LUX_MARCH_FLAGS} -O2 -g -gdwarf-4 -fno-omit-frame-pointer -fno-strict-aliasing")

# Integrator debug instrumentation.
option(LUX2_INTEGRATOR_DEBUG "Compile integrator debug instrumentation" OFF)
if(LUX2_INTEGRATOR_DEBUG)
	ADD_DEFINITIONS(-DLUX2_INTEGRATOR_DEBUG)
endif()

# SPPM instrumentation.
option(LUX2_SPPM_DEBUG "Compile SPPM phase and hashgrid timing instrumentation" OFF)
if(LUX2_SPPM_DEBUG)
	ADD_DEFINITIONS(-DLUX2_SPPM_DEBUG)
endif()

# Medium tracking cap/majorant counters (checked by lux2heterogeneouscheck).
option(LUX2_MEDIUM_CAP_COUNTERS "Compile medium tracking counters" OFF)
if(LUX2_MEDIUM_CAP_COUNTERS)
	ADD_DEFINITIONS(-DLUX2_MEDIUM_CAP_COUNTERS)
endif()

# Hugepage backed render buffers (vertex arenas, film accumulators, tables).
option(LUX_USE_HUGEPAGES "Back lux2 render buffers with huge pages" ON)
if(LUX_USE_HUGEPAGES)
	ADD_DEFINITIONS(-DLUX_USE_HUGEPAGES)
endif()

# Bins install to CMAKE_INSTALL_PREFIX.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
	set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install" CACHE PATH
		"Where lux2 binaries are installed" FORCE)
endif()

####################
# Build liblux2.so #
####################

file(GLOB_RECURSE LUX2_CORE_SRC CONFIGURE_DEPENDS
	core/*.cpp
	core/**/*.cpp
	shapes/*.cpp
	textures/*.cpp
	materials/*.cpp
	media/*.cpp
	samplers/*.cpp
	pixelsamplers/*.cpp
	filters/*.cpp
	cameras/*.cpp
	lights/*.cpp
	film/*.cpp
	integrators/*.cpp
	renderers/*.cpp
	tonemaps/*.cpp
)

# Bison/Flex generate these at build time.
list(APPEND LUX2_CORE_SRC
	${BISON_Lux2Parser_OUTPUTS}
	${FLEX_Lux2Lexer_OUTPUTS}
)

ADD_LIBRARY(lux2 SHARED
	${LUX2_CORE_SRC}
)

# core/blender_noise.* is a port of legacy Blender noise for compatibility.
set_source_files_properties(
    core/blender_noise.cpp
    textures/blender_texlib.cpp
    textures/blender_base.cpp
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off"
)

TARGET_INCLUDE_DIRECTORIES(lux2 PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_BINARY_DIR}
)

# Installed copy resolves tbb/embree from its own directory.
SET_TARGET_PROPERTIES(lux2 PROPERTIES
	INSTALL_RPATH "$ORIGIN"
)

# Share the libtbb used by Embree.
TARGET_LINK_LIBRARIES(lux2 PUBLIC
	${LUX2_EMBREE_TARGET} TBB::tbb
	OpenEXR::OpenEXR OpenEXR::Iex Imath::Imath PNG::PNG
	libjpeg-turbo::jpeg-static TIFF::tiff ZLIB::ZLIB)

# Optional NUMA support.
if(LUX2_HAVE_NUMA)
	TARGET_INCLUDE_DIRECTORIES(lux2 PRIVATE ${NUMA_INCLUDE_DIR})
	TARGET_LINK_LIBRARIES(lux2 PUBLIC ${NUMA_LIBRARY})
endif()

###############
# Build tests #
###############

# Test check executables are only built in Debug configuration.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	add_subdirectory(tests)
endif()


#####################
# Build lux2console #
#####################

ADD_EXECUTABLE(lux2console
	console/lux2console.cpp
)

TARGET_INCLUDE_DIRECTORIES(lux2console PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
)

TARGET_LINK_LIBRARIES(lux2console PRIVATE
	lux2
	${LUX2_EMBREE_TARGET}
	Threads::Threads
)

SET_TARGET_PROPERTIES(lux2console PROPERTIES
	BUILD_WITH_INSTALL_RPATH TRUE
	INSTALL_RPATH "$ORIGIN"
)

####################
# Build lux2worker #
####################

# NUMA render node..
ADD_EXECUTABLE(lux2worker
	console/lux2worker.cpp
)

TARGET_INCLUDE_DIRECTORIES(lux2worker PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
)

TARGET_LINK_LIBRARIES(lux2worker PRIVATE
	lux2
	${LUX2_EMBREE_TARGET}
	Threads::Threads
	${CMAKE_DL_LIBS}
)

# lux2worker is spawned from the build tree by tests, so it needs
# automatic absolute build RPATH.
SET_TARGET_PROPERTIES(lux2worker PROPERTIES
	INSTALL_RPATH "$ORIGIN"
	SKIP_BUILD_RPATH FALSE
	BUILD_WITH_INSTALL_RPATH FALSE
	INSTALL_RPATH_USE_LINK_PATH TRUE
)

INSTALL(TARGETS lux2worker RUNTIME DESTINATION .)

##################
# Build pylux.so #
##################

# Python bindings for Blender integration.
option(LUX_BUILD_PYTHON "Build the pylux Python module" ON)
if(LUX_BUILD_PYTHON)
	file(GLOB LUX_PY_INC_DIR ${INC_DIR}/python3.*)
	if(NOT EXISTS ${LUX_PY_INC_DIR}/Python.h)
		message(WARNING "pylux: CPython headers not found under ${INC_DIR}; skipping")
	else()
		ADD_LIBRARY(pylux MODULE
			python/pylux.cpp
			python/pycontext.cpp
			python/pydynload.cpp
			python/pyfleximage.cpp
		)

		TARGET_INCLUDE_DIRECTORIES(pylux PRIVATE
			${CMAKE_CURRENT_SOURCE_DIR}
			${INC_DIR}
			${LUX_PY_INC_DIR}
		)

		TARGET_LINK_LIBRARIES(pylux PRIVATE lux2)

		# Extension module.
		SET_TARGET_PROPERTIES(pylux PROPERTIES
			PREFIX ""
			SUFFIX ".so"
			BUILD_WITH_INSTALL_RPATH TRUE
			INSTALL_RPATH "$ORIGIN"
		)

		INSTALL(TARGETS pylux LIBRARY DESTINATION .)
	endif()
endif()

# Sanitizer compile & link flags (for debugging).
set(SANITIZER_FLAGS
    -O3
    -g
    -fno-omit-frame-pointer
    -fno-strict-aliasing
    -fno-optimize-sibling-calls
    -fsanitize=address,undefined
    -fno-sanitize-recover=all
)

# Apply to shared library and executable targets
# target_compile_options(lux2 PRIVATE ${SANITIZER_FLAGS})
# target_link_options(lux2 PRIVATE -fsanitize=address,undefined)

# target_compile_options(lux2console PRIVATE ${SANITIZER_FLAGS})
# target_link_options(lux2console PRIVATE -fsanitize=address,undefined)

#################
# Install rules #
#################

# CMAKE_INSTALL_PREFIX is the release directory.
INSTALL(TARGETS lux2 LIBRARY DESTINATION .)
INSTALL(TARGETS lux2console RUNTIME DESTINATION .)
