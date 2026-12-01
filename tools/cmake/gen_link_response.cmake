# Generates the emcc response file used to link the OCCT wasm module.
#
# The executable has ~4900 object files; passing them on a single command line
# exceeds the Windows command line limits.  emcc supports GCC-style response
# files ("emcc @file"), so the object list and the link flags are written to a
# response file here and the link step only passes "@<rspfile>".
#
# Required variables:
#   OBJECTS_DIR  - directory searched recursively for the object files
#   OUTPUT_JS    - path of the generated <variant>.js
#   OUTPUT_RSP   - path of the response file to write
# Optional variables:
#   CONVERTER    - ON for the STEP/IGES -> GLB converter variant (occt-convert)

if (NOT DEFINED OBJECTS_DIR OR NOT DEFINED OUTPUT_JS OR NOT DEFINED OUTPUT_RSP)
	message (FATAL_ERROR "gen_link_response.cmake: OBJECTS_DIR, OUTPUT_JS and OUTPUT_RSP are required")
endif ()

file (GLOB_RECURSE OcctObjects
	"${OBJECTS_DIR}/*.o"
	"${OBJECTS_DIR}/*.obj"
)
list (LENGTH OcctObjects OcctObjectCount)
if (OcctObjectCount EQUAL 0)
	message (FATAL_ERROR "gen_link_response.cmake: no object files found under ${OBJECTS_DIR}")
endif ()

get_filename_component (OcctOutputDir "${OUTPUT_JS}" DIRECTORY)
file (MAKE_DIRECTORY "${OcctOutputDir}")

set (OcctLinkArgs)
if (CONVERTER)
	# MEMFS is used for the GLB output / PNG files, and the JS glue passes the
	# input bytes as a _malloc'ed pointer.
	# The converter is used server-side in Node for large models (50-100 MB
	# STEP/IGES): 4 GB is the wasm32 memory maximum and 64 MB C++ stack avoids
	# stack overflow on deeply nested assemblies in the importers.  4 GB requires
	# Node or a desktop browser with 64-bit wasm memory support.
	list (APPEND OcctLinkArgs
		"-sEXPORT_NAME=occtconvert"
		"-sFORCE_FILESYSTEM=1"
		"-sEXPORTED_FUNCTIONS=_malloc,_free"
		"-sEXPORTED_RUNTIME_METHODS=FS"
		"-sSTACK_SIZE=67108864"
		"-sMAXIMUM_MEMORY=4294967296"
		"-sINITIAL_MEMORY=268435456"
	)
else ()
	list (APPEND OcctLinkArgs
		"-sEXPORT_NAME=occtimportjs"
		"-sSTACK_SIZE=10MB"
	)
endif ()

foreach (OcctObject IN LISTS OcctObjects)
	string (REPLACE "\\" "/" OcctObject "${OcctObject}")
	list (APPEND OcctLinkArgs "${OcctObject}")
endforeach ()

list (APPEND OcctLinkArgs
	"-o" "${OUTPUT_JS}"
	"-Oz"
	"-sMODULARIZE=1"
	"-sALLOW_MEMORY_GROWTH=1"
	"--no-heap-copy"
	"--bind"
	"-fwasm-exceptions"
	"-fexceptions"
)

set (OcctRspContents "")
foreach (OcctArg IN LISTS OcctLinkArgs)
	string (REPLACE "\\" "/" OcctArg "${OcctArg}")
	string (APPEND OcctRspContents "${OcctArg}\n")
endforeach ()
file (WRITE "${OUTPUT_RSP}" "${OcctRspContents}")
message (STATUS "gen_link_response: wrote ${OUTPUT_RSP} (${OcctObjectCount} objects)")
