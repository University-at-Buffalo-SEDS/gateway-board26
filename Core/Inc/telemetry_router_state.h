/* The board's SEDSnet router and its lazy constructor (telemetry.c), without
 * the STM32 HAL that telemetry.h pulls in. telemetry.h includes this header;
 * Core/Inc/board_corelib_port.h includes it alone, so CoreLib's sources build
 * against the board's router with only the SEDSnet include path. */
#ifndef TELEMETRY_ROUTER_STATE_H
#define TELEMETRY_ROUTER_STATE_H
#include <stdint.h>
#include "sedsnet_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  SedsRouter *r;
  uint8_t created;
  uint64_t start_time;
} RouterState;

extern RouterState g_router;

SedsResult init_telemetry_router(void);

#ifdef __cplusplus
}
#endif

#endif /* TELEMETRY_ROUTER_STATE_H */
