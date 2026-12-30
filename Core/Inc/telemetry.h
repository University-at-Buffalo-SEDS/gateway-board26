#pragma once
#include "sedsnet_config.h"
#include "stm32g4xx_hal.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RouterState, g_router and init_telemetry_router() (no HAL dependency, so
 * CoreLib can be built against them: Core/Inc/board_corelib_port.h). */
#include "telemetry_router_state.h"

SedsResult tx_send(const uint8_t *bytes, size_t len, void *user);

SedsResult on_radio_packet(const SedsPacketView *pkt, void *user);
SedsResult on_time_sync_packet(const SedsPacketView *pkt, void *user);

SedsResult init_telemetry_router(void);

/* ThreadX-wide serialization for every runtime entry into the SEDSNet router.
 * Implemented by telemetry_hooks.c and recursive so router callbacks may
 * safely re-enter through the C allocation/transport hooks. */
void telemetry_lock(void);
void telemetry_unlock(void);

SedsResult log_telemetry_synchronous(SedsDataType data_type, const void *data,
                                     size_t element_count, size_t element_size);

SedsResult log_telemetry_asynchronous(SedsDataType data_type, const void *data,
                                      size_t element_count, size_t element_size);

SedsResult log_telemetry_string_asynchronous(SedsDataType data_type, const char *str);

SedsResult dispatch_tx_queue(void);

void rx_asynchronous(const uint8_t *bytes, size_t len);

SedsResult process_rx_queue(void);

SedsResult dispatch_tx_queue_timeout(uint32_t timeout_ms);
SedsResult process_rx_queue_timeout(uint32_t timeout_ms);
SedsResult process_all_queues_timeout(uint32_t timeout_ms);
/* Router queue depths (packets), for ingress pacing and stall detection. */
void telemetry_router_queue_depth(uint32_t *rx, uint32_t *tx);
uint32_t telemetry_router_rx_backlog(void);
/* Changes whenever the UART or CAN egress queue accepts a packet. */
uint32_t telemetry_egress_count(void);

SedsResult print_telemetry_error(int32_t error_code);
SedsResult log_error_asynchronous(const char *fmt, ...);
SedsResult log_error_synchronous(const char *fmt, ...);
SedsResult log_error_asyncronous(const char *fmt, ...);
SedsResult log_error_syncronous(const char *fmt, ...);

SedsResult telemetry_poll_timesync(void);
SedsResult telemetry_announce_discovery(void);
SedsResult telemetry_poll_discovery(void);

uint64_t telemetry_now_ms(void);
uint64_t telemetry_unix_ms(void);
uint64_t telemetry_unix_s(void);
uint8_t telemetry_unix_is_valid(void);

void telemetry_set_unix_time_ms(uint64_t unix_ms);

void telemetry_hil_capture_requested_snapshot(void);

void die(const char *fmt, ...);

#ifdef __cplusplus
}
#endif
