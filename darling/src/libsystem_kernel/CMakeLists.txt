project(darling-libsystem_kernel)

cmake_minimum_required(VERSION 3.13)
if(COMMAND cmake_policy)
	cmake_policy(SET CMP0003 NEW)
	cmake_policy(SET CMP0018 NEW)
endif(COMMAND cmake_policy)

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# the emulation of XNU over Linux: a macOS host has the real kernel
if (NOT DARLING_HOST_XNU)
	add_subdirectory(emulation)
endif()

# The SSE options are for the Intel slices only
darling_archs(_sse_archs FAMILY x86)
darling_xarch_flags(_sse_flags ARCHS ${_sse_archs} OPTIONS -msse -msse2 -msse3)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${_sse_flags}")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -w -fblocks -ffreestanding")

# Why -bind_at_load is necessary:
# I couldn't find something like -Bsymbolic in Apple's ld
# -> internal functions are being resolved by dyld
# -> dyld places stubs -> stubs go into dyld_stub_binder at first use
# -> there is a temporary loss of 16-byte stack alignment in __darling_bsd_syscall
# -> dyld_stub_binder checks for this and bails out with a SIGSEGV
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -D__DARWIN_UNIX03 -fPIC -w -nostdinc -Wl,-bind_at_load")
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -nostdlib")

#set(DYLIB_INSTALL_NAME "/usr/lib/system/libsystem_c.dylib")
#add_darling_library(fakelibc SHARED fakelibc.c)
#make_fat(fakelibc)
#set(DYLIB_INSTALL_NAME "/usr/lib/system/libdyld.dylib")
#add_darling_library(fakedyld SHARED fakedyld.c)
#make_fat(fakedyld)

add_definitions(-DHAVE_STDINT_H=1)
add_definitions(-DPRIVATE=1)

add_subdirectory(libsyscall)

# The ppc slice has the pre-UNIX03 select (the plain _select symbol that programs built for Mac OS X 10.2 bind), compiled
# as the other slices do: without the extensions that name the select$DARWIN_EXTSN variant
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/libsyscall/wrappers/legacy/select.c PROPERTIES
	PPC_COMPILE_FLAGS "-U_DARWIN_C_SOURCE -U__DARWIN_UNIX03 -D__DARWIN_UNIX03=0 -U__DARWIN_C_LEVEL")
# and the UNIX03 ones (select$UNIX2003 and the rest), as in the i386 slice
set_source_files_properties(
	${CMAKE_CURRENT_SOURCE_DIR}/libsyscall/wrappers/cancelable/select.c
	${CMAKE_CURRENT_SOURCE_DIR}/libsyscall/wrappers/cancelable/select-cancel.c
	PROPERTIES PPC_COMPILE_FLAGS "-U_DARWIN_C_SOURCE")

set(DYLIB_INSTALL_NAME "/usr/lib/system/libsystem_kernel.dylib")
if (DARLING_HOST_XNU)
	# Stubs for Darling-specific exports expected by frameworks when running on real XNU.
	add_library(host_xnu_shim OBJECT host_xnu_shim.c)
	# no sibling library exists in this build yet
	add_circular(system_kernel FAT
		OBJECTS
			$<TARGET_OBJECTS:libsyscall_64>
			$<TARGET_OBJECTS:libsyscall>
			${libsyscall_pre1050_objects}
			$<TARGET_OBJECTS:libsyscall_dynamic>
			$<TARGET_OBJECTS:host_xnu_shim>
		DEPENDENCIES
			libsimple_darling
	)
else()
add_circular(system_kernel FAT PPC PPC_STRICT
	PPC_SIBLINGS system_c system_malloc system_pthread platform system_dyld compiler_rt
	PPC_SOURCES
		${libsyscall_ppc_sources}
		${libsyscall_ppc_dynamic_sources}
		${CMAKE_CURRENT_SOURCE_DIR}/ppc/darling_ppc_support.c
	# the translation to Linux, as in the other slices
	PPC_OBJECT_LIBRARIES emulation
	PPC_INCLUDE_DIRECTORIES
		${libsyscall_ppc_include_directories}
	PPC_OPTIONS
		${libsyscall_ppc_options}
	# the pre-UNIX2003 names of the cancelable calls (Mac OS X 10.4 binaries and libc ask for them)
	PPC_LINK_OPTIONS -alias_list ${CMAKE_CURRENT_SOURCE_DIR}/ppc/aliases.txt
	OBJECTS
		$<IF:$<BOOL:${BUILD_TARGET_32BIT}>,$<TARGET_OBJECTS:libsyscall_32>,>
		$<IF:$<BOOL:${BUILD_TARGET_64BIT}>,$<TARGET_OBJECTS:libsyscall_64>,>
		$<TARGET_OBJECTS:libsyscall>
		${libsyscall_pre1050_objects}
		$<TARGET_OBJECTS:libsyscall_dynamic>
		$<TARGET_OBJECTS:kqueue>
		$<TARGET_OBJECTS:emulation>
	SIBLINGS
		system_c
		compiler_rt
		system_dyld
	DEPENDENCIES
		libsimple_darling
	UPWARD
		system_malloc
		system_pthread
)
endif()
if (DARLING_PPC)
	# the ppc slice compiles the MIG interfaces generated in libsyscall/
	foreach (ppc_target system_kernel_ppc system_kernel_ppc_firstpass)
		if (TARGET ${ppc_target})
			add_dependencies(${ppc_target} libsyscall_generate_mig_headers libsyscall_generate_mig_internal_headers libsyscall_generate_mig_ppc_sources
				rtsig_h generate_dserver_rpc_wrappers)
		endif ()
	endforeach ()
	# The static library the ppc dyld links, as system_kernel_static32 is for the i386 one
	darling_ppc_static_library(system_kernel_static
		SOURCES
			${libsyscall_ppc_sources}
			${CMAKE_CURRENT_SOURCE_DIR}/ppc/darling_ppc_support.c
		INCLUDE_DIRECTORIES ${libsyscall_ppc_include_directories}
		COMPILE_OPTIONS ${libsyscall_ppc_options}
		OBJECT_LIBRARIES emulation_dyld
		DEPENDS libsyscall_generate_mig_headers libsyscall_generate_mig_internal_headers
			libsyscall_generate_mig_ppc_sources rtsig_h generate_dserver_rpc_wrappers)
endif ()
#target_link_libraries(system_kernel system_duct platform_static32 platform_static64)
make_fat(system_kernel)
if (DARLING_HOST_XNU)
	# the final dylib needs the sibling libraries: build only the firstpass one until they exist
	set_target_properties(system_kernel PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

set(_emulation_dyld_objects "")
if (NOT DARLING_HOST_XNU)
	set(_emulation_dyld_objects $<TARGET_OBJECTS:emulation_dyld>)
endif()

if (BUILD_TARGET_32BIT)
	add_library(system_kernel_static32 STATIC
		$<TARGET_OBJECTS:libsyscall_32>
		$<TARGET_OBJECTS:libsyscall>
		${libsyscall_pre1050_objects}
		${_emulation_dyld_objects}
	)
	target_link_libraries(system_kernel_static32 PRIVATE
		libsimple_darling
	)
endif()

if (BUILD_TARGET_64BIT)
	add_library(system_kernel_static64 STATIC
		$<TARGET_OBJECTS:libsyscall_64>
		$<TARGET_OBJECTS:libsyscall>
		${libsyscall_pre1050_objects}
		${_emulation_dyld_objects}
	)
	target_link_libraries(system_kernel_static64 PRIVATE
		libsimple_darling
	)
endif()

install(TARGETS system_kernel DESTINATION libexec/darling/usr/lib/system)

add_dependencies(system_kernel migcom)
