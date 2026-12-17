# kepyur web: native/dsp + native/radio + wifi-sdr (+ devourer) as WebAssembly, the adapter reached over
# WebUSB through libusb's Emscripten backend (web/libusb). Configure with emcmake: scripts/build-web.sh.
cmake_minimum_required(VERSION 3.21)
project(kepyur_web C CXX)
if(NOT EMSCRIPTEN)
  message(FATAL_ERROR "configure with emcmake (scripts/build-web.sh)")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# JSPI (blocking libusb calls wait on WebUSB promises) needs wasm exceptions; -pthread: libusb's event loop and
# the radio's threads use shared memory, so the page must be cross-origin isolated (COOP/COEP).
set(KP_EXC -fwasm-exceptions -pthread)
add_compile_options(${KP_EXC} -msimd128)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)

add_subdirectory(${ROOT}/third_party/wifi-sdr wifi-sdr EXCLUDE_FROM_ALL)
# the stream's bulk-IN reads queued from JavaScript (wifi-sdr bulkin_js.h; worker.js wsdrBulkStart/Stop): libusb's
# proxied transfers missed the chip's deadline at 20 MS/s (90.8 % of banks, 11 restarts in 20 s; this: 100 %, 0)
target_compile_definitions(wsdrcore PRIVATE WSDR_JS_BULKIN)

include(${ROOT}/native/dsp/sources.cmake)
add_library(kepyur_dsp STATIC ${KEPYUR_DSP_SOURCES})
target_include_directories(kepyur_dsp PUBLIC ${ROOT}/native/dsp)
target_compile_options(kepyur_dsp PRIVATE -O3 -ffast-math)
# HDZero (native/dsp/hdz/README.md): plain C++ with compiler vector types, so -msimd128 vectorises it here too
add_library(kepyur_hdz STATIC ${ROOT}/native/dsp/hdz/tables.cpp ${ROOT}/native/dsp/hdz/blocks.cpp
  ${ROOT}/native/dsp/hdz/resample.cpp ${ROOT}/native/dsp/hdz/fft.cpp ${ROOT}/native/dsp/hdz/frontend.cpp
  ${ROOT}/native/dsp/hdz/datalink.cpp ${ROOT}/native/dsp/hdz/hdz.cpp ${ROOT}/native/dsp/hdz/select.cpp
  ${ROOT}/native/dsp/hdz/channel.cpp ${ROOT}/native/dsp/hdz/prefix.cpp ${ROOT}/native/dsp/hdz/doubt.cpp)
target_include_directories(kepyur_hdz PUBLIC ${ROOT}/native/dsp/hdz)
target_link_libraries(kepyur_hdz PUBLIC kepyur_dsp)
target_compile_options(kepyur_hdz PRIVATE -O3 -ffast-math)

set(LIBUSB_PREFIX "" CACHE PATH "where web/libusb installed libusb-1.0.a")
# usb_abort.cpp: WebUSB cannot cancel a transfer; a stopped stream's reads are aborted instead (--wrap)
# both systems; WebUSB carries 40 MS/s (steady on macOS, not on every host: analog falls back to 20 by itself)
add_executable(kepyur kepyur_web.cpp usb_abort.cpp ${ROOT}/native/radio/radio.cpp ${ROOT}/native/radio/watch_analog.cpp
  ${ROOT}/native/radio/watch_hdz.cpp ${ROOT}/native/radio/rules.cpp ${ROOT}/native/radio/cores.cpp
  ${ROOT}/native/radio/blind_spot_repair.cpp ${ROOT}/native/radio/analog_gain.cpp)
target_include_directories(kepyur PRIVATE ${ROOT}/native/radio)
target_compile_options(kepyur PRIVATE -O2 -Wall)
target_link_libraries(kepyur kepyur_hdz kepyur_dsp wsdrcore)
target_link_directories(kepyur PRIVATE ${LIBUSB_PREFIX}/lib)
# A fixed heap (growth + pthreads slows every heap access), a thread pool (the radio up to 7 with HDZero, the
# receiver and libusb a few, the bridge 3: 20 leaves room), 1 MB stacks.
target_link_options(kepyur PRIVATE ${KP_EXC} -sJSPI -lembind -sENVIRONMENT=web,worker -sMODULARIZE -sEXPORT_ES6
  -sINITIAL_MEMORY=512MB -sSTACK_SIZE=1MB -sDEFAULT_PTHREAD_STACK_SIZE=1MB -sPTHREAD_POOL_SIZE=20
  -sEXPORT_NAME=createKepyur
  -Wl,--wrap=libusb_cancel_transfer -Wl,--wrap=libusb_submit_transfer
  -sEXPORTED_FUNCTIONS=_kp_init,_kp_cmd,_kp_frame_ack,_malloc,_free
  -sEXPORTED_RUNTIME_METHODS=stringToNewUTF8,HEAPU8,HEAP32)
set_target_properties(kepyur PROPERTIES SUFFIX ".js")
