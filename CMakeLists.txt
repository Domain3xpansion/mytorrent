cmake_minimum_required(VERSION 3.20)
project(mytorrent LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug)
endif()

option(MYTORRENT_SANITIZE "Build with AddressSanitizer and UBSan" ON)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Flags shared by every target
# ---------------------------------------------------------------------------
add_library(mytorrent_options INTERFACE)
target_compile_options(mytorrent_options INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(MYTORRENT_SANITIZE)
  target_compile_options(mytorrent_options INTERFACE
    -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(mytorrent_options INTERFACE
    -fsanitize=address,undefined)
endif()

# Standalone Asio (header-only): the event loop for network code
add_library(mytorrent_asio INTERFACE)
target_compile_definitions(mytorrent_asio INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED)
target_link_libraries(mytorrent_asio INTERFACE Threads::Threads)

# ---------------------------------------------------------------------------
# Library: all our real code lives here
# ---------------------------------------------------------------------------
add_library(mytorrent_lib STATIC
  # utilities
  src/util/version.cpp
  src/util/bytes.cpp
  src/util/text.cpp
  src/util/sha1.cpp
  src/util/file.cpp
  src/util/http.cpp
  # bencode
  src/bencode/decode.cpp
  # torrent files, storage and pieces
  src/torrent/path_check.cpp
  src/torrent/metainfo.cpp
  src/torrent/storage.cpp
  src/torrent/piece_manager.cpp
  # trackers
  src/tracker/announce.cpp
  src/tracker/response.cpp
  src/tracker/http_tracker.cpp
  src/tracker/udp_packets.cpp
  src/tracker/udp_url.cpp
  src/tracker/udp_tracker.cpp
  src/tracker/tracker.cpp
  # the peer wire protocol
  src/peer/handshake.cpp
  src/peer/messages.cpp
  src/peer/message_parser.cpp
  src/peer/peer_connection.cpp
  src/peer/bitfield.cpp
  src/peer/peer_state.cpp
  src/engine/availability.cpp
  src/engine/piece_picker.cpp
  src/engine/request_tracker.cpp
  src/engine/peer_book.cpp
  src/engine/session.cpp)
target_include_directories(mytorrent_lib PUBLIC src)
target_link_libraries(mytorrent_lib PUBLIC mytorrent_options mytorrent_asio OpenSSL::Crypto CURL::libcurl)

# ---------------------------------------------------------------------------
# Executables
# ---------------------------------------------------------------------------
add_executable(mytorrent src/main.cpp)
target_link_libraries(mytorrent PRIVATE mytorrent_lib)

# A small program that teaches the event loop (see examples/asio_playground.cpp)
add_executable(asio_playground examples/asio_playground.cpp)
target_link_libraries(asio_playground PRIVATE mytorrent_options mytorrent_asio)

add_executable(peer_probe examples/peer_probe.cpp)
target_link_libraries(peer_probe PRIVATE mytorrent_lib)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
enable_testing()
find_package(Catch2 3 REQUIRED)

add_executable(mytorrent_tests
  tests/test_smoke.cpp
  tests/test_bencode_value.cpp
  tests/test_bencode_decode.cpp
  tests/test_bencode_ranges.cpp
  tests/test_sha1.cpp
  tests/test_file.cpp
  tests/test_path_check.cpp
  tests/test_metainfo.cpp
  tests/test_storage.cpp
  tests/test_piece_manager.cpp
  tests/test_url_encode.cpp
  tests/test_announce.cpp
  tests/test_tracker_response.cpp
  tests/test_http.cpp
  tests/test_http_tracker.cpp
  tests/test_byte_order.cpp
  tests/test_udp_packets.cpp
  tests/test_udp_url.cpp
  tests/test_udp_tracker.cpp
  tests/test_text.cpp
  tests/test_tracker.cpp
  tests/test_handshake.cpp
  tests/test_messages.cpp
  tests/test_message_parser.cpp
  tests/test_peer_connection.cpp
  tests/test_bitfield.cpp
  tests/test_peer_state.cpp
  tests/test_availability.cpp
  tests/test_piece_picker.cpp
  tests/test_request_tracker.cpp
  tests/test_download_view.cpp
  tests/test_peer_book.cpp
  tests/test_session.cpp)
target_compile_definitions(mytorrent_tests PRIVATE
  MYTORRENT_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")
target_link_libraries(mytorrent_tests PRIVATE mytorrent_lib Catch2::Catch2WithMain Threads::Threads)
add_test(NAME mytorrent_tests COMMAND mytorrent_tests)