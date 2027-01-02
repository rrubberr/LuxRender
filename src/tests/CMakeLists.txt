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

# Create a lux2 check executable + test registration. Optional ARG is passed
# to the test binary; optional WORKING_DIR sets working directory.
function(add_lux2_check)
	cmake_parse_arguments(CHECK "" "NAME;WORKING_DIR;ARG" "SOURCES;LINKS" ${ARGN})

	add_executable(${CHECK_NAME} ${CHECK_SOURCES})
	target_include_directories(${CHECK_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
	target_link_libraries(${CHECK_NAME} PRIVATE ${CHECK_LINKS})

	# liblux2.so installs one level up (DESTINATION .); find it from tests/.
	set_target_properties(${CHECK_NAME} PROPERTIES INSTALL_RPATH "$ORIGIN/..")

	if(CHECK_ARG)
		add_test(NAME ${CHECK_NAME} COMMAND ${CHECK_NAME} ${CHECK_ARG})
	else()
		add_test(NAME ${CHECK_NAME} COMMAND ${CHECK_NAME})
	endif()
	if(CHECK_WORKING_DIR)
		set_tests_properties(${CHECK_NAME} PROPERTIES WORKING_DIRECTORY ${CHECK_WORKING_DIR})
	endif()

	# Collect the check binary under <release>/tests.
	install(TARGETS ${CHECK_NAME} RUNTIME DESTINATION tests)
endfunction()

add_lux2_check(
	NAME lux2corecheck
	SOURCES core_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2fftcheck
	SOURCES fft_check.cpp
	LINKS lux2 TBB::tbb Threads::Threads
)

# Legacy lashes map, plus synthetic maps.
set(LUX2_GLARE_DATA ${CMAKE_CURRENT_SOURCE_DIR}/glare_ref)

add_lux2_check(
	NAME lux2glarecheck
	SOURCES glare_check.cpp
	LINKS lux2 TBB::tbb Threads::Threads
	ARG ${LUX2_GLARE_DATA}
)
set_tests_properties(lux2glarecheck PROPERTIES TIMEOUT 300)

add_lux2_check(
	NAME lux2flmcheck
	SOURCES flm_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2flmfilmcheck
	SOURCES flm_film_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2hugeallocheck
	SOURCES huge_alloc_check.cpp
	LINKS lux2
)

# The default mode is a fast correctness suite, the
# benchmarks behind --bench/--all are manual.
add_lux2_check(
	NAME lux2hugeallocprobe
	SOURCES huge_alloc_probe.cpp
	LINKS lux2
)

set_tests_properties(lux2hugeallocprobe PROPERTIES TIMEOUT 180)

# SPPM gather kernels: point grid, hitpoint gather, job cursors. Need TBB.
add_lux2_check(
	NAME lux2sppmgridcheck
	SOURCES sppm_grid_check.cpp
	LINKS lux2 TBB::tbb Threads::Threads
)
set_tests_properties(lux2sppmgridcheck PROPERTIES TIMEOUT 300)

add_lux2_check(
	NAME lux2sppmgathercheck
	SOURCES sppm_gather_check.cpp
	LINKS lux2 TBB::tbb Threads::Threads
)
set_tests_properties(lux2sppmgathercheck PROPERTIES TIMEOUT 300)

add_lux2_check(
	NAME lux2sppmjobscheck
	SOURCES sppm_jobs_check.cpp
	LINKS lux2 TBB::tbb Threads::Threads
)
set_tests_properties(lux2sppmjobscheck PROPERTIES TIMEOUT 300)

# Cornell Box scene data.
set(LUX2_CORNELL_DATA ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cornell_box/cornell_box/Scene/00001)

add_lux2_check(
	NAME lux2foundationcheck
	SOURCES foundation_check.cpp
	LINKS lux2
	ARG ${LUX2_CORNELL_DATA}/floor_0000_m000.ply
)

set_tests_properties(lux2foundationcheck PROPERTIES TIMEOUT 120)

add_lux2_check(
	NAME lux2mediumcheck
	SOURCES medium_check.cpp
	LINKS lux2
)

set_tests_properties(lux2mediumcheck PROPERTIES TIMEOUT 120)

add_lux2_check(
	NAME lux2heterogeneouscheck
	SOURCES heterogeneous_check.cpp
	LINKS lux2
)

set_tests_properties(lux2heterogeneouscheck PROPERTIES TIMEOUT 180)

add_lux2_check(
	NAME lux2qmccheck
	SOURCES qmc_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2samplercheck
	SOURCES sampler_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2pixelsamplercheck
	SOURCES pixelsampler_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2filtercheck
	SOURCES filter_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2cameracheck
	SOURCES camera_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2arealightcheck
	SOURCES area_light_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2infinitelightcheck
	SOURCES infinite_light_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2filmcheck
	SOURCES film_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2tonemapcheck
	SOURCES tonemap_check.cpp
	LINKS lux2
)

add_lux2_check(
	NAME lux2statscheck
	SOURCES stats_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2imageiocheck
	SOURCES imageio_check.cpp
	LINKS lux2
	WORKING_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

add_lux2_check(
	NAME lux2tgacheck
	SOURCES tga_check.cpp
	LINKS lux2
	WORKING_DIR ${CMAKE_CURRENT_BINARY_DIR}
)

add_lux2_check(
	NAME lux2bsdfdispatchcheck
	SOURCES bsdf_dispatch_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2texturecheck
	SOURCES texture_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2mappingcheck
	SOURCES mapping_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2noisecheck
	SOURCES noise_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2blendernoisecheck
	SOURCES blender_noise_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2noisefamilycheck
	SOURCES noise_family_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2combinercheck
	SOURCES combiner_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2materialcheck
	SOURCES material_check.cpp
	LINKS lux2 Threads::Threads
)

add_lux2_check(
	NAME lux2neelayercheck
	SOURCES nee_layer_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
)

add_lux2_check(
	NAME lux2advancecheck
	SOURCES advance_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
)

add_lux2_check(
	NAME lux2pathcollapsecheck
	SOURCES path_collapse_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
)

set_tests_properties(lux2pathcollapsecheck PROPERTIES TIMEOUT 300)

add_lux2_check(
	NAME lux2shapecheck
	SOURCES shape_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
	ARG ${LUX2_CORNELL_DATA}/floor_0000_m000.ply
)

add_lux2_check(
	NAME lux2embreecheck
	SOURCES embree_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
)

# scene_wiring_check builds scenes in memory.
add_lux2_check(
	NAME lux2scenewiringcheck
	SOURCES scene_wiring_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
)

add_lux2_check(
	NAME lux2pathcheck
	SOURCES path_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} Threads::Threads
)

add_lux2_check(
	NAME lux2threadpoolcheck
	SOURCES threadpool_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} TBB::tbb Threads::Threads
)

# Multinode film snapshot/combine primitives.
add_lux2_check(
	NAME lux2filmsnapshotcheck
	SOURCES film_snapshot_check.cpp
	LINKS lux2
)

# NUMA node binding. Skips when NUMA is unavailable.
add_lux2_check(
	NAME lux2numabindcheck
	SOURCES numa_bind_check.cpp
	LINKS lux2
)
# NUMA worker spawn handshake.
add_lux2_check(
	NAME lux2numaspawncheck
	SOURCES numa_spawn_check.cpp
	LINKS lux2
)
set_tests_properties(lux2numaspawncheck PROPERTIES
	ENVIRONMENT "LUX2_WORKER_BINARY=${RELEASE_DIR}/lux2worker")
# Pinning mode variants verify arena workers are affinitized to hardware.
add_lux2_check(
	NAME lux2threadpoolcheck_pinthreads
	SOURCES threadpool_check.cpp
	ARG --pin threads
	LINKS lux2 ${LUX2_EMBREE_TARGET} TBB::tbb Threads::Threads
)

add_lux2_check(
	NAME lux2threadpoolcheck_pincores
	SOURCES threadpool_check.cpp
	ARG --pin cores
	LINKS lux2 ${LUX2_EMBREE_TARGET} TBB::tbb Threads::Threads
)

add_lux2_check(
	NAME lux2renderercheck
	SOURCES renderer_check.cpp
	LINKS lux2 ${LUX2_EMBREE_TARGET} TBB::tbb Threads::Threads
)

# Colorcheck includes a reference implementation.
add_executable(lux2colorcheck color_check.cpp color_ref/color_ref.cpp)
set_target_properties(lux2colorcheck PROPERTIES INSTALL_RPATH "$ORIGIN/..")
target_include_directories(lux2colorcheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(lux2colorcheck PRIVATE lux2)
add_test(NAME lux2colorcheck COMMAND lux2colorcheck)
install(TARGETS lux2colorcheck RUNTIME DESTINATION tests)

# Photometriccheck uses the colorref illuminant SPD.
add_executable(lux2photometriccheck photometric_check.cpp color_ref/color_ref.cpp)
set_target_properties(lux2photometriccheck PROPERTIES INSTALL_RPATH "$ORIGIN/..")
target_include_directories(lux2photometriccheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(lux2photometriccheck PRIVATE lux2)
add_test(NAME lux2photometriccheck COMMAND lux2photometriccheck)
set_tests_properties(lux2photometriccheck PROPERTIES TIMEOUT 180)
install(TARGETS lux2photometriccheck RUNTIME DESTINATION tests)
