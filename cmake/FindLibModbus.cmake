set(_LIBMODBUS_HINTS)
if (LIBMODBUS_ROOT)
    list(APPEND _LIBMODBUS_HINTS "${LIBMODBUS_ROOT}")
endif ()
if (DEFINED ENV{LIBMODBUS_ROOT})
    list(APPEND _LIBMODBUS_HINTS "$ENV{LIBMODBUS_ROOT}")
endif ()
if (DEFINED ENV{LIBMODBUS_DIR})
    list(APPEND _LIBMODBUS_HINTS "$ENV{LIBMODBUS_DIR}")
endif ()

find_path(LIBMODBUS_INCLUDE_DIR
        NAMES modbus/modbus.h
        HINTS ${_LIBMODBUS_HINTS}
        PATH_SUFFIXES include
)

find_library(LIBMODBUS_LIBRARY
        NAMES modbus libmodbus
        HINTS ${_LIBMODBUS_HINTS}
        PATH_SUFFIXES lib lib64
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(LibModbus
        REQUIRED_VARS LIBMODBUS_INCLUDE_DIR LIBMODBUS_LIBRARY
)

if (LibModbus_FOUND)
    add_library(LibModbus::LibModbus UNKNOWN IMPORTED)
    set_target_properties(LibModbus::LibModbus PROPERTIES
            IMPORTED_LOCATION "${LIBMODBUS_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${LIBMODBUS_INCLUDE_DIR}"
    )
endif ()
