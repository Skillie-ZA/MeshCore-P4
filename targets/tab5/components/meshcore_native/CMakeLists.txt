# Upstream MeshCore (companion_radio) + RadioLib + rweather Crypto, built natively under ESP-IDF
# for the Tab5 (ESP32-P4) with a small Arduino shim. Upstream trees are used unmodified.
set(MC MeshCore)
set(RL RadioLib/src)

file(GLOB RL_SRCS
    ${CMAKE_CURRENT_LIST_DIR}/${RL}/*.cpp
    ${CMAKE_CURRENT_LIST_DIR}/${RL}/utils/*.cpp
    ${CMAKE_CURRENT_LIST_DIR}/${RL}/modules/SX126x/*.cpp
    ${CMAKE_CURRENT_LIST_DIR}/${RL}/protocols/PhysicalLayer/*.cpp)
file(GLOB ED_SRCS ${CMAKE_CURRENT_LIST_DIR}/${MC}/lib/ed25519/*.c)

idf_component_register(
    SRCS
        ${RL_SRCS}
        ${ED_SRCS}
        "Crypto/Crypto.cpp" "Crypto/Hash.cpp" "Crypto/SHA256.cpp" "Crypto/SHA512.cpp"
        "Crypto/AES128.cpp" "Crypto/AESCommon.cpp" "Crypto/AESEsp32.cpp" "Crypto/BlockCipher.cpp"
        "Crypto/Ed25519.cpp" "Crypto/Curve25519.cpp" "Crypto/BigNumberUtil.cpp"
        "${MC}/src/Dispatcher.cpp" "${MC}/src/Identity.cpp" "${MC}/src/Mesh.cpp"
        "${MC}/src/Packet.cpp" "${MC}/src/Utils.cpp"
        "${MC}/src/helpers/BaseChatMesh.cpp" "${MC}/src/helpers/AdvertDataHelpers.cpp"
        "${MC}/src/helpers/TxtDataHelpers.cpp" "${MC}/src/helpers/StaticPoolPacketManager.cpp"
        "${MC}/src/helpers/IdentityStore.cpp" "${MC}/src/helpers/TransportKeyStore.cpp"
        "${MC}/src/helpers/RegionMap.cpp" "${MC}/src/helpers/CommonRadioPrefs.cpp"
        "${MC}/src/helpers/ConfigSerializer.cpp" "${MC}/src/helpers/DynamicConfigSerializer.cpp"
        "${MC}/src/helpers/radiolib/RadioLibWrappers.cpp"
        "${MC}/examples/companion_radio/MyMesh.cpp" "${MC}/examples/companion_radio/DataStore.cpp"
        "shim/arduino_shim.cpp"
        "port/EspIdfHal.cpp" "port/target.cpp" "port/native_node.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS
        "port" "shim" "Crypto" "base64" "${RL}"
        "${MC}/src" "${MC}/lib/ed25519" "${MC}/examples/companion_radio"
    PRIV_REQUIRES
        esp_driver_spi esp_driver_gpio esp_timer nvs_flash spiffs esp_hw_support esp_rom log mbedtls
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP32=1 ESP32_PLATFORM=1 NDEBUG
    RADIOLIB_STATIC_ONLY=1 RADIOLIB_GODMODE=1
    RADIOLIB_EXCLUDE_CC1101=1 RADIOLIB_EXCLUDE_RF69=1 RADIOLIB_EXCLUDE_SX1231=1
    RADIOLIB_EXCLUDE_SI443X=1 RADIOLIB_EXCLUDE_RFM2X=1 RADIOLIB_EXCLUDE_SX128X=1
    RADIOLIB_EXCLUDE_SX127X=1 RADIOLIB_EXCLUDE_LR11X0=1 RADIOLIB_EXCLUDE_LR2021=1
    RADIOLIB_EXCLUDE_NRF24=1
    RADIOLIB_EXCLUDE_AFSK=1 RADIOLIB_EXCLUDE_AX25=1 RADIOLIB_EXCLUDE_HELLSCHREIBER=1
    RADIOLIB_EXCLUDE_MORSE=1 RADIOLIB_EXCLUDE_APRS=1 RADIOLIB_EXCLUDE_BELL=1
    RADIOLIB_EXCLUDE_RTTY=1 RADIOLIB_EXCLUDE_SSTV=1 RADIOLIB_EXCLUDE_PAGER=1
    RADIOLIB_EXCLUDE_FSK4=1 RADIOLIB_EXCLUDE_LORAWAN=1 RADIOLIB_EXCLUDE_ADSB=1
    # MeshCore build flags (platformio.ini [arduino_base] / Xiao_S3_WIO), TX/advert-on-boot off
    LORA_FREQ=869.618 LORA_BW=62.5 LORA_SF=8 LORA_CR=8
    LORA_TX_POWER=22 MAX_LORA_TX_POWER=22
    USE_SX1262 RADIO_CLASS=CustomSX1262 WRAPPER_CLASS=GatedSX1262Wrapper
    SX126X_DIO2_AS_RF_SWITCH=true SX126X_RX_BOOSTED_GAIN=1 SX126X_CURRENT_LIMIT=140
    MAX_CONTACTS=350 MAX_GROUP_CHANNELS=40 OFFLINE_QUEUE_SIZE=256
    ENABLE_PRIVATE_KEY_IMPORT=1 ENABLE_PRIVATE_KEY_EXPORT=1
)
target_compile_options(${COMPONENT_LIB} PRIVATE -w -Wno-error -fpermissive)

# Arduino sketches get Arduino.h implicitly; give the MeshCore + port sources the shim the same way
# (RadioLib is built in its own non-Arduino "generic" mode and does not get it).
file(GLOB_RECURSE MC_CXX ${CMAKE_CURRENT_LIST_DIR}/${MC}/src/*.cpp ${CMAKE_CURRENT_LIST_DIR}/${MC}/examples/companion_radio/*.cpp
                         ${CMAKE_CURRENT_LIST_DIR}/port/*.cpp)
set_source_files_properties(${MC_CXX} PROPERTIES COMPILE_OPTIONS "-include;Arduino.h")
# Upstream factory reset (CMD_FACTORY_RESET) calls nvs_flash_erase(), which would wipe the whole Tab5
# app NVS (Wi-Fi, pairing, settings). Route it to a guard that only clears the native node's keys.
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/${MC}/examples/companion_radio/DataStore.cpp
    PROPERTIES COMPILE_DEFINITIONS "nvs_flash_erase=mc_nvs_erase_guard")

# Bench self-test without a radio: idf.py -B build_selftest_native -DNATIVE_SELFTEST_NO_RADIO=1 build
if(NATIVE_SELFTEST_NO_RADIO)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NATIVE_SELFTEST_NO_RADIO=1)
endif()
