list(APPEND ADD_INCLUDE "."
                        )

list(APPEND ADD_SRCS "src/main.c"
                     "src/lcd_probe.c"
                     )

register_component()
