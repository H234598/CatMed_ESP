if(NOT DEFINED KATMED_MBEDTLS_SOURCE)
    set(_katmed_host_idf "$ENV{IDF_PATH}")
    if(_katmed_host_idf STREQUAL "")
        execute_process(
            COMMAND bash "${CMAKE_CURRENT_LIST_DIR}/idf_env.sh" --idf-path
            OUTPUT_VARIABLE _katmed_host_idf
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _katmed_host_idf_result)
        if(NOT _katmed_host_idf_result STREQUAL "0" OR _katmed_host_idf STREQUAL "")
            message(FATAL_ERROR "Could not resolve the shared Katmed ESP-IDF SDK")
        endif()
        unset(_katmed_host_idf_result)
    endif()
    set(KATMED_MBEDTLS_SOURCE "${_katmed_host_idf}/components/mbedtls/mbedtls" CACHE PATH
        "Pinned ESP-IDF mbedTLS source used by host and firmware")
    unset(_katmed_host_idf)
endif()
if(NOT EXISTS "${KATMED_MBEDTLS_SOURCE}/include/mbedtls/ssl.h" OR
   NOT EXISTS "${KATMED_MBEDTLS_SOURCE}/tf-psa-crypto/include/mbedtls/md.h")
    message(FATAL_ERROR "The shared ESP-IDF mbedTLS source is missing. Check IDF_PATH or KATMED_MBEDTLS_SOURCE.")
endif()
