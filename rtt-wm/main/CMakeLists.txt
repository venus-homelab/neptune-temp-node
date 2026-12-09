list(APPEND ADD_INCLUDE ".")
list(APPEND ADD_INCLUDE "inc")
list(APPEND ADD_INCLUDE "inc/rtt")
list(APPEND ADD_INCLUDE "/home/hesper/homelab/tmp/wm_iot_sdk/components/wm_hal/include")
list(APPEND ADD_INCLUDE "/home/hesper/homelab/tmp/wm_iot_sdk/components/wm_soc/w80x/include")
list(APPEND ADD_INCLUDE "/home/hesper/homelab/tmp/wm_iot_sdk/components/xt804/include")
list(APPEND ADD_INCLUDE "/home/hesper/homelab/tmp/wm_iot_sdk/components/xt804/include/csi_core")

file(GLOB NANO_SRCS "src/nano/*.c")
file(GLOB NANO_LIBCPU_C "src/nano/libcpu/*.c")
list(APPEND ADD_SRCS "src/main.c" "src/boot_trace.c" ${NANO_SRCS} ${NANO_LIBCPU_C})
list(APPEND ADD_SRCS "src/nano/libcpu/context_x804.s")

register_component()
