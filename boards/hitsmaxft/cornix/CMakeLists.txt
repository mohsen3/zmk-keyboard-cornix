zephyr_library()
zephyr_library_sources(pinmux.c)
zephyr_library_include_directories(${ZEPHYR_BASE}/drivers)

if(CONFIG_CORNIX_CHARGE_LED)
  zephyr_library_sources(charge_led.c)
  zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
endif()
