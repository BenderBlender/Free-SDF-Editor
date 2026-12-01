if(NOT DEFINED PROGRAM OR PROGRAM STREQUAL "")
    message(FATAL_ERROR "Не задан путь к тестовой программе через -DPROGRAM")
endif()

if(NOT DEFINED MODE OR NOT MODE MATCHES "^(stall|gpu|fence|replay)$")
    message(FATAL_ERROR "Недопустимый режим проверки '${MODE}'")
endif()

if(MODE STREQUAL "stall")
    set(limit_variable "SDF_BENCH_WALL_MS=100")
    set(expected_marker "BENCH_LIMIT WALL_TIME")
    set(program_args)
elseif(MODE STREQUAL "replay")
    set(limit_variable --unset=SDF_BENCH_GPU_MS --unset=SDF_BENCH_WALL_MS)
    set(expected_marker "BENCH_LIMIT GPU_BUDGET measured_ms=2000.000000 limit_ms=2000.000000")
    set(program_args replay)
elseif(MODE STREQUAL "fence")
    set(limit_variable "SDF_BENCH_WALL_MS=3000")
    set(expected_marker "BENCH_LIMIT FENCE_TIMEOUT")
    set(program_args fence)
else()
    set(limit_variable "SDF_BENCH_GPU_MS=0.001")
    set(expected_marker "BENCH_LIMIT GPU_BUDGET")
    set(program_args 1000 64)
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env ${limit_variable} "${PROGRAM}" ${program_args}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 8
)

if(NOT "${result}" STREQUAL "3")
    message(FATAL_ERROR
        "Ожидался код выхода 3, получено '${result}'.\n"
        "stdout:\n${stdout}\n"
        "stderr:\n${stderr}")
endif()

string(FIND "${stderr}" "${expected_marker}" marker_position)
if(marker_position EQUAL -1)
    message(FATAL_ERROR
        "В stderr не найден ожидаемый маркер '${expected_marker}'.\n"
        "stdout:\n${stdout}\n"
        "stderr:\n${stderr}")
endif()
