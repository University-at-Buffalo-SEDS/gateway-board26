#include "board_clock_us.h"
#include "sedsnet_link_estimate.h"
/* CAN nominal bit rate: PCLK1 170 MHz / prescaler 2 / (1 + 19 + 4) tq: the fill CAN-FD bus,
 * frames without bit-rate switch (main.c MX_FDCAN2_Init). */
#define BOARD_CAN_NOMINAL_BIT_RATE 3541666U
#include "can_tx_queue.h"
#include "board_commissioning.h"

#ifdef TELEMETRY_ENABLED
extern int telemetry_router_enter(void);
extern int telemetry_router_leave(void);
#endif
#include "can_tx_queue.h"
#include "board_health.h"
#ifdef TELEMETRY_USE_TLSF
#include "telemetry_tlsf.h"
#endif
// telemetry.c
#include "telemetry.h"
#include "flight_state_cache.h"
#include "board_recovery_transport.h"
#include "sim_network_probe.h"
#include "board_can_priority.h"
#include "gateway_status_probe.h"
volatile uint32_t g_gateway_protocol_ack_path[4];
#ifdef GATEWAY_HIL_DIAGNOSTICS
volatile gateway_status_probe g_gateway_status_path[4];
gateway_probe_template g_gateway_status_templates[2][GATEWAY_STATUS_TEMPLATE_CAPACITY];
uint32_t g_gateway_status_next[2];
#endif
#include "ota_stream.h"

#include "app_threadx.h"
#ifdef TELEMETRY_BOARD_LINK_UART
#include "board_link_uart.h"
#endif
#include "can_bus.h"
#include "main.h"
#include "sedsnet_config.h"
#ifdef TELEMETRY_ENABLED
#include <seds/corelib.h> /* LOG, SAFETY (docs/corelib.md) */
#endif
#ifdef SEDS_ENABLE_COMPACT_PACKET_STORE
#ifndef GATEWAY_PACKET_ARENA_BYTES
#define GATEWAY_PACKET_ARENA_BYTES 2048U
#endif
#ifndef GATEWAY_PACKET_ARENA_HANDLES
#define GATEWAY_PACKET_ARENA_HANDLES 16U
#endif
#define BOARD_PACKET_ARENA_BYTES GATEWAY_PACKET_ARENA_BYTES
#define BOARD_PACKET_ARENA_HANDLES GATEWAY_PACKET_ARENA_HANDLES
#define g_board_packet_store_init_result g_gateway_packet_store_init_result
#include "board_packet_store.h"
SedsPacketStoreStats g_gateway_packet_store_stats;
#endif
#include "stm32g4xx_hal.h"
#include "telemetry_uart.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef TELEMETRY_ENABLED
static void print_data_no_telem(void *data, size_t len) {
  (void)data;
  (void)len;
}
#endif

#if defined(__GNUC__) || defined(__clang__)
#define UNUSED_FUNCTION __attribute__((unused))
#else
#define UNUSED_FUNCTION
#endif

#ifndef TELEMETRY_TIMESYNC_MASTER_PRIO
#define TELEMETRY_TIMESYNC_MASTER_PRIO (-1)
#endif

#ifndef TELEMETRY_TIMESYNC_SOURCE_TIMEOUT_MS
#define TELEMETRY_TIMESYNC_SOURCE_TIMEOUT_MS 5000U
#endif

#ifndef TELEMETRY_TIMESYNC_ANNOUNCE_INTERVAL_MS
#define TELEMETRY_TIMESYNC_ANNOUNCE_INTERVAL_MS 2000U
#endif

#ifndef TELEMETRY_TIMESYNC_REQUEST_INTERVAL_MS
#define TELEMETRY_TIMESYNC_REQUEST_INTERVAL_MS 2000U
#endif

#ifndef TX_TIMER_TICKS_PER_SECOND
#error "TX_TIMER_TICKS_PER_SECOND must be defined by ThreadX."
#endif

#define TELEMETRY_TIMESYNC_ROLE_CONSUMER 0U
#define TELEMETRY_TIMESYNC_ROLE_SOURCE 1U
static uint8_t g_can_rx_subscribed = 0U;
#ifdef TELEMETRY_BOARD_LINK_UART
static uint8_t g_board_link_rx_subscribed = 0U;
#endif
static int32_t g_can_side_id = -1;
#define BOARD_CAN_MAX_FRAME_BYTES CAN_TX_ALIGNED_FRAME_BYTES
/* This is the receive cache for the whole shared CAN segment, not one
 * dictionary per board. Four entries churn under DAQ + valve + actuator
 * traffic, costing allocations and dropping compact frames between refreshes.
 * Keep a bounded aggregate cache while allocator admission protects growth. */
#define BOARD_SIDE_TRANSPORT_TEMPLATES 32U
#ifdef TELEMETRY_BOARD_LINK_UART
static int32_t g_board_link_side_id = -1;
#endif

#define GATEWAY_UART_MAX_FRAME_BYTES TELEMETRY_UART_MAX_PAYLOAD
/* Bounded UART dictionary; keep the retained footprint within the MCU pool. */
#define GATEWAY_SIDE_TRANSPORT_TEMPLATES 16U
static uint8_t g_local_unix_valid = 0U;
static uint64_t g_local_unix_ms = 0ULL;

static uint8_t g_discovery_schema_announced = 0U;
static uint64_t g_discovery_schema_retry_ms = 0ULL;

#define TELEMETRY_ROUTER_RETRY_MS 500U
#ifdef TELEMETRY_ENABLED
static uint32_t g_router_retry_after_ms;
#endif
RouterState g_router = {.r = NULL, .created = 0U, .start_time = 0ULL};

#ifdef GATEWAY_HIL_DIAGNOSTICS
/* Write 1 to g_gateway_hil_snapshot_request through ST-Link. The telemetry
 * thread captures each JSON document once, then publishes ready=1. This is
 * deliberately absent from production images so diagnostics cannot consume
 * routing bandwidth or permanently reduce heap headroom. */
volatile uint32_t g_gateway_hil_snapshot_request = 0U;
volatile uint32_t g_gateway_hil_snapshot_ready = 0U;
volatile int32_t g_gateway_hil_topology_result = SEDS_ERR;
volatile int32_t g_gateway_hil_runtime_result = SEDS_ERR;
char g_gateway_hil_topology[4096];
char g_gateway_hil_runtime[3072];
#endif

/* Requested once by a debugger: 1 GS, 2 AB, 3 VB, 4 DAQ, 5 release.
 * One-peer export avoids cloning the full network topology. */
volatile uint32_t g_gateway_peer_probe_request;
volatile int32_t g_gateway_peer_probe_result;
char *g_gateway_peer_probe_json;
static uint32_t peer_probe_tick;
#if defined(SEDS_FIRMWARE_SIM_TEST) || defined(GATEWAY_HIL_DIAGNOSTICS)
/* Request 8 copies pending replay metadata without allocating diagnostic JSON. */
SedsReliablePendingRow g_gateway_pending_probe_rows[1] __attribute__((used, externally_visible));
volatile uint32_t g_gateway_pending_probe_index __attribute__((used, externally_visible));
volatile int32_t g_gateway_pending_probe_count __attribute__((used, externally_visible));
volatile uint32_t g_gateway_pending_probe_tick __attribute__((used, externally_visible));
#endif

extern void *telemetry_can_tx_allocate(size_t bytes);
extern void telemetryFree(void *ptr);

SedsResult tx_send(const uint8_t *bytes, size_t len, void *user);

/* Exported simulator/HIL health signals. A linked-bay test requires both a
 * remote discovery topology change and a valid SEDSNet network clock. */
volatile uint32_t g_telemetry_discovery_seen = 0U;
volatile uint32_t g_telemetry_timesync_valid = 0U;
volatile uint32_t g_telemetry_network_ready = 0U;
volatile uint32_t g_telemetry_peer_mask = 0U;
volatile uint32_t g_sim_heartbeat_attempts = 0U;
volatile uint32_t g_sim_heartbeat_ok = 0U;
volatile uint32_t g_sim_heartbeat_fail = 0U;
volatile uint32_t g_sim_heartbeat_wire_tx = 0U;
volatile uint32_t g_sim_uart_egress_peer_mask = 0U;
volatile uint32_t g_sim_can_heartbeat_ingress_mask = 0U;
volatile uint32_t g_sim_can_rx_callback_count = 0U;
volatile uint32_t g_sim_can_heartbeat_count = 0U;
volatile uint32_t g_sim_can_heartbeat_unrecognized = 0U;
volatile uint32_t g_sim_can_last_data_type = 0U;
volatile uint32_t g_sim_can_last_source_address = 0U;
volatile uint32_t g_sim_can_umbilical_status_count = 0U;
volatile uint32_t g_sim_uart_last_data_type = 0U;
volatile uint32_t g_sim_uart_valve_command_count = 0U;
volatile uint32_t g_sim_can_valve_command_tx_count = 0U;
volatile uint32_t g_sim_uart_router_receive_fail = 0U;
volatile int32_t g_sim_uart_router_last_result = 0;
#ifdef SEDS_FIRMWARE_SIM_TEST
volatile uint32_t g_sim_uart_admission_fail;
volatile uint32_t g_sim_uart_valve_admission_fail;
volatile uint32_t g_sim_uart_admission_last_type;
volatile uint32_t g_sim_uart_valve_admission_free;
volatile uint32_t g_sim_uart_valve_admission_additional;
volatile uint32_t g_sim_uart_valve_admission_largest;
volatile uint32_t g_sim_uart_valve_admission_reason;
volatile uint32_t g_sim_uart_valve_admission_reserve_low;
volatile uint32_t g_sim_uart_valve_admission_reserve_high;
#endif
volatile uint32_t g_sim_gateway_pilot_open_status = 0U;

static void telemetry_signal_deserialize_failure(void) {
  /* Keep GREEN_LED reserved for UART activity indication during bring-up. */
}

static uint64_t tx_raw_now_ms_locked(void) {
  const uint32_t ticks32 = (uint32_t)tx_time_get();
  return ((uint64_t)ticks32 * 1000ULL) / (uint64_t)TX_TIMER_TICKS_PER_SECOND;
}

static UNUSED_FUNCTION uint64_t tx_raw_now_ms(void *user) {
  (void)user;
  return tx_raw_now_ms_locked();
}

void telemetry_uart_handle_command(const uint8_t *payload, size_t len) {
  char text[TELEMETRY_UART_MAX_PAYLOAD + 1U];
  size_t text_len = 0U;

  if (!payload || len == 0U) {
    return;
  }

  text_len = (len > TELEMETRY_UART_MAX_PAYLOAD) ? TELEMETRY_UART_MAX_PAYLOAD : len;
  memcpy(text, payload, text_len);
  text[text_len] = '\0';
  printf("[uart cmd] %s", text);
}

void telemetry_uart_handle_raw_ascii(const uint8_t *payload, size_t len) {
  if (!payload || len == 0U) {
    return;
  }

  printf("[uart raw ascii] %.*s\r\n", (int)len, (const char *)payload);
}

static void telemetry_uart_handle_data_locked(const uint8_t *payload, size_t len) {
#ifndef TELEMETRY_ENABLED
  (void)payload;
  (void)len;
#else
  SedsResult result = SEDS_OK;

  if (payload == NULL || len == 0U) {
    return;
  }
#ifdef SEDS_FIRMWARE_SIM_TEST
  g_sim_uart_last_data_type = sim_probe_packed_data_type(payload, len);
  if (g_sim_uart_last_data_type == (uint32_t)SEDS_DT_VALVE_COMMAND) {
    g_sim_uart_valve_command_count++;
  }
#endif
  sim_probe_observe_packed(payload, len);

  /* Packed sides may carry SEDSNet's SDT full/compact transport wrapper. It
   * is intentionally not a canonical packet, so validating it with the raw
   * packet validator rejects every valid Pico-Fi frame. Let the side-aware
   * router decode and validate its own transport envelope. */
  if (telemetry_uart_side_id() < 0) {
    result = seds_pkt_validate_packed(payload, len);
  }
  if (result != SEDS_OK) {
#ifdef SEDS_FIRMWARE_SIM_TEST
    g_sim_uart_router_receive_fail++;
    g_sim_uart_router_last_result = (int32_t)result;
#endif
    telemetry_uart_note_deserialize_result(0U);
    (void)log_error_asynchronous("UART dropped invalid serialized payload: %d len=%u\r\n",
                                 (int)result, (unsigned)len);
    telemetry_signal_deserialize_failure();
    return;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return;
  }

  /* Decode the side envelope and copy into prioritized network RX storage.
   * Routing a complete schema/command here can exceed the UART byte budget
   * and leave CAN undrained for an entire expensive network operation. */
  const size_t rejected_before = seds_memory_admission_rejected();

  if (telemetry_uart_side_id() >= 0) {
    result = seds_router_rx_packed_packet_to_queue_from_side(
        g_router.r, (uint32_t)telemetry_uart_side_id(), payload, len);
  } else {
    result = seds_router_rx_packed_packet_to_queue(g_router.r, payload, len);
  }

  if (result != SEDS_OK && seds_memory_admission_rejected() != rejected_before) {
#ifdef SEDS_FIRMWARE_SIM_TEST
    ++g_sim_uart_admission_fail;
    g_sim_uart_admission_last_type = g_sim_uart_last_data_type;
    if (g_sim_uart_last_data_type == (uint32_t)SEDS_DT_VALVE_COMMAND) {
      ++g_sim_uart_valve_admission_fail;
#ifdef TELEMETRY_USE_TLSF
      g_sim_uart_valve_admission_free = g_gateway_admission_last_free;
      g_sim_uart_valve_admission_additional = g_gateway_admission_last_additional;
      g_sim_uart_valve_admission_largest = g_gateway_admission_last_largest;
      g_sim_uart_valve_admission_reason = g_gateway_admission_last_reason;
      const uint64_t reserve = telemetry_tlsf_reserve_mask();
      g_sim_uart_valve_admission_reserve_low = (uint32_t)reserve;
      g_sim_uart_valve_admission_reserve_high = (uint32_t)(reserve >> 32U);
#endif
    }
#endif
    return;
  }
  if (result != SEDS_OK) {
    telemetry_uart_note_deserialize_result(0U);
    (void)log_error_asynchronous("UART enqueue failed: %d len=%u\r\n", (int)result,
                                 (unsigned)len);
    (void)print_telemetry_error(result);
    telemetry_signal_deserialize_failure();
    return;
  }

#ifdef SEDS_FIRMWARE_SIM_TEST
  g_sim_uart_router_last_result = (int32_t)result;
#endif
  telemetry_uart_note_deserialize_result(1U);
#endif
}

void telemetry_uart_handle_data(const uint8_t *payload, size_t len) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return;
#endif
  telemetry_uart_handle_data_locked(payload, len);
#ifdef TELEMETRY_ENABLED
  (void)telemetry_router_leave();
#endif
}


static uint8_t telemetry_timesync_is_source(void) {
  return (TELEMETRY_TIMESYNC_MASTER_PRIO >= 0) ? 1U : 0U;
}

static uint64_t telemetry_timesync_priority(void) {
  // Holdover consumers must yield when RF (1) or GroundStation (50) returns.
  return telemetry_timesync_is_source() ? (uint64_t)TELEMETRY_TIMESYNC_MASTER_PRIO : 100ULL;
}

static uint32_t telemetry_timesync_role(void) {
  return telemetry_timesync_is_source() ? TELEMETRY_TIMESYNC_ROLE_SOURCE
                                        : TELEMETRY_TIMESYNC_ROLE_CONSUMER;
}

static bool telemetry_unix_ms_to_utc(uint64_t unix_ms, int32_t *year, uint8_t *month,
                                     uint8_t *day, uint8_t *hour, uint8_t *minute,
                                     uint8_t *second, uint16_t *millisecond) {
  static const uint16_t days_before_month[12] = {0U,   31U,  59U,  90U,  120U, 151U,
                                                 181U, 212U, 243U, 273U, 304U, 334U};
  uint64_t whole_seconds = unix_ms / 1000ULL;
  const uint64_t days_since_epoch = whole_seconds / 86400ULL;
  uint32_t seconds_of_day = (uint32_t)(whole_seconds % 86400ULL);
  int32_t y = 1970;
  uint64_t days = days_since_epoch;

  if (!year || !month || !day || !hour || !minute || !second || !millisecond) {
    return false;
  }

  while (1) {
    const uint32_t y_u32 = (uint32_t)y;
    const uint8_t leap =
        ((y_u32 % 4U) == 0U && ((y_u32 % 100U) != 0U || (y_u32 % 400U) == 0U)) ? 1U : 0U;
    const uint32_t days_in_year = leap ? 366U : 365U;
    if (days < days_in_year) {
      uint8_t m = 1U;
      uint32_t day_of_year = (uint32_t)days;
      for (; m <= 12U; ++m) {
        uint32_t month_start = days_before_month[m - 1U];
        uint32_t month_end =
            (m < 12U) ? days_before_month[m] : (uint32_t)(leap ? 366U : 365U);
        /* In a leap year February ends a day later and every later month starts a
         * day later (adding the day from March on only made 29 February "March 0"). */
        if (leap && m > 2U) month_start += 1U;
        if (leap && m >= 2U && m < 12U) month_end += 1U;
        if (day_of_year < month_end) {
          *year = y;
          *month = m;
          *day = (uint8_t)(day_of_year - month_start + 1U);
          *hour = (uint8_t)(seconds_of_day / 3600U);
          *minute = (uint8_t)((seconds_of_day % 3600U) / 60U);
          *second = (uint8_t)(seconds_of_day % 60U);
          *millisecond = (uint16_t)(unix_ms % 1000ULL);
          return true;
        }
      }
      return false;
    }
    days -= days_in_year;
    ++y;
  }
}

static SedsResult telemetry_apply_local_unix_time_locked(SedsRouter *router) {
  int32_t year = 0;
  uint8_t month = 0;
  uint8_t day = 0;
  uint8_t hour = 0;
  uint8_t minute = 0;
  uint8_t second = 0;
  uint16_t millisecond = 0;

  if (!router || !telemetry_timesync_is_source() || !g_local_unix_valid) {
    return SEDS_OK;
  }

  if (!telemetry_unix_ms_to_utc(g_local_unix_ms, &year, &month, &day, &hour, &minute,
                                &second, &millisecond)) {
    return SEDS_BAD_ARG;
  }

  return seds_router_set_local_network_datetime_millis(router, year, month, day, hour, minute,
                                                       second, millisecond);
}

#ifdef TELEMETRY_ENABLED
/* Safety traffic outranks SEDSnet network control (time sync); data stays
 * below. SEDSnet's urgent table, through CoreLib SAFETY (docs/corelib.md):
 * ABORT and FLIGHT_COMMAND, the two types this board declared before.
 * VALVE_COMMAND and ACTUATOR_COMMAND join at the SEDSnet 11.1 bump. */
SEDS_CORE_SAFETY_TABLE(k_telemetry_safety, SEDS_DT_ABORT, SEDS_DT_FLIGHT_COMMAND);

/* Optional services that failed, sent in BOARD_HEALTH word 6 bits 16..23
 * (board_health.c), the bits PowerBoard26 uses: 0x10 = the safety types were
 * not declared urgent. */
#define TELEMETRY_SERVICE_SAFETY 0x10U
#define TELEMETRY_SERVICE_RETRY_MS 5000U
volatile uint32_t g_telemetry_service_faults;
volatile int32_t g_telemetry_service_last_error;
static uint32_t g_telemetry_safety_retry_ms;

/* Every type is checked before any is declared (an unknown type declares
 * none; a full urgent table keeps the ones declared before it). A refusal
 * never stops the board: the router, both sides, discovery and BOARD_HEALTH
 * keep running; it is printed ("failed services 0x10"), reported in
 * BOARD_HEALTH word 6 bit 20 and retried every TELEMETRY_SERVICE_RETRY_MS
 * from the time-sync poll. The type it stopped at is
 * seds_core_safety_failed_type(). */
static void telemetry_declare_safety_locked(void) {
  const seds_core_status_t status = seds_core_declare_safety_types(&k_telemetry_safety);
  if (status == SEDS_CORE_OK) {
    g_telemetry_service_faults &= ~TELEMETRY_SERVICE_SAFETY;
    g_telemetry_safety_retry_ms = 0U;
    return;
  }
  g_telemetry_service_faults |= TELEMETRY_SERVICE_SAFETY;
  g_telemetry_service_last_error = (int32_t)status;
  printf("Error: failed services 0x%lx (%d)\r\n", (unsigned long)TELEMETRY_SERVICE_SAFETY, (int)status);
  g_telemetry_safety_retry_ms = (uint32_t)tx_raw_now_ms_locked() + TELEMETRY_SERVICE_RETRY_MS;
  if (g_telemetry_safety_retry_ms == 0U) g_telemetry_safety_retry_ms = 1U;
}

static void telemetry_retry_safety_locked(void) {
  if ((g_telemetry_service_faults & TELEMETRY_SERVICE_SAFETY) == 0U) return;
  if ((int32_t)((uint32_t)tx_raw_now_ms_locked() - g_telemetry_safety_retry_ms) < 0) return;
  telemetry_declare_safety_locked();
}
#endif

static SedsResult telemetry_configure_timesync_locked(SedsRouter *router) {
  SedsResult result;

  if (!router) {
    return SEDS_BAD_ARG;
  }

#ifdef TELEMETRY_ENABLED
  /* The safety types first, before time sync, as they always were. A
   * refusal does not fail the router (see telemetry_declare_safety_locked). */
  telemetry_declare_safety_locked();
#endif
  result = seds_router_configure_timesync(
      router, true, telemetry_timesync_role(), telemetry_timesync_priority(),
      (uint64_t)TELEMETRY_TIMESYNC_SOURCE_TIMEOUT_MS,
      (uint64_t)TELEMETRY_TIMESYNC_ANNOUNCE_INTERVAL_MS,
      (uint64_t)TELEMETRY_TIMESYNC_REQUEST_INTERVAL_MS);
  if (result != SEDS_OK) {
    return result;
  }

  return telemetry_apply_local_unix_time_locked(router);
}

uint64_t telemetry_now_ms(void) { return tx_raw_now_ms_locked(); }

static uint64_t telemetry_unix_ms_locked(void) {
#ifndef TELEMETRY_ENABLED
  return g_local_unix_valid ? g_local_unix_ms : 0ULL;
#else
  uint64_t unix_ms = 0ULL;

  if (g_router.r) {
    SedsResult result;

    result = seds_router_get_network_time_ms(g_router.r, &unix_ms);

    if (result == SEDS_OK) {
      return unix_ms;
    }
  }

  if (telemetry_timesync_is_source() && g_local_unix_valid) {
    return g_local_unix_ms;
  }

  return 0ULL;
#endif
}

uint64_t telemetry_unix_ms(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return 0;
#endif
  uint64_t result = telemetry_unix_ms_locked();
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave()) return 0;
#endif
  return result;
}


uint64_t telemetry_unix_s(void) { return telemetry_unix_ms() / 1000ULL; }

uint8_t telemetry_unix_is_valid(void) { return telemetry_unix_ms() != 0ULL ? 1U : 0U; }

static void telemetry_set_unix_time_ms_locked(uint64_t unix_ms) {
  g_local_unix_ms = unix_ms;
  g_local_unix_valid = (unix_ms != 0ULL) ? 1U : 0U;

#ifdef TELEMETRY_ENABLED
  if (g_router.r != NULL) {

    (void)telemetry_apply_local_unix_time_locked(g_router.r);

  }
#endif
}

void telemetry_set_unix_time_ms(uint64_t unix_ms) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return;
#endif
  telemetry_set_unix_time_ms_locked(unix_ms);
#ifdef TELEMETRY_ENABLED
  (void)telemetry_router_leave();
#endif
}


#ifdef SEDS_FIRMWARE_SIM_TEST
/* Reuse the existing SIM-only failure snapshot until an OOM replaces it.
 * Keep the instrumented image within the physical SRAM budget. */
#include "sim_failure_snapshot.h"
#define g_gateway_memory_counters g_telemetry_alloc_failure_stack
#define g_gateway_queue_counters (g_telemetry_alloc_failure_stack + 20U)
#else
/* Borrow-only snapshots for a live ST-Link capture. No JSON buffer, network
 * traffic or heap allocation is needed to distinguish queue/budget pressure. */
volatile uint32_t g_gateway_memory_counters[16];
volatile uint32_t g_gateway_queue_counters[16];
#endif
static void telemetry_hil_capture_requested_snapshot_locked(void) {
  static uint32_t last_memory_snapshot;
  const uint32_t snapshot_tick = HAL_GetTick();
  if (g_router.r && (uint32_t)(snapshot_tick - last_memory_snapshot) >= 1000U) {
    uint32_t counters[16];
    uint32_t queues[16];

    const int32_t count = seds_router_copy_memory_counters(g_router.r, counters, 16U);
    const int32_t queue_count = seds_router_copy_queue_counters(g_router.r, queues, 16U);

    if (count == 16) for (unsigned i = 0; i < 16U; ++i) g_gateway_memory_counters[i] = counters[i];
    if (queue_count == 16) for (unsigned i = 0; i < 16U; ++i) g_gateway_queue_counters[i] = queues[i];
#ifdef SEDS_FIRMWARE_SIM_TEST
    /* Borrow-only metadata query: distinguish a refused remote priority merge
     * from a tight queue/fragment budget without another diagnostic buffer. */
    SedsDataTypeInfo gps_info = {0};
    const SedsResult gps_result = seds_dtype_get_info(
        (uint32_t)SEDS_DT_GPS_DATA, NULL, 0U, &gps_info);
    g_gateway_memory_counters[16] = gps_info.priority;
    g_gateway_memory_counters[17] = gps_result == SEDS_OK && gps_info.exists;
#endif
    last_memory_snapshot = snapshot_tick;
  }
  const uint32_t request = g_gateway_peer_probe_request;
  const uint32_t now = HAL_GetTick();
#if defined(SEDS_FIRMWARE_SIM_TEST) || defined(GATEWAY_HIL_DIAGNOSTICS)
  if (request == 8U && g_router.r != NULL) {

    g_gateway_pending_probe_count = seds_router_copy_reliable_pending(
        g_router.r, g_gateway_pending_probe_index, g_gateway_pending_probe_rows, 1U);

    g_gateway_pending_probe_tick = now;
    g_gateway_peer_probe_request = 0U;
    return;
  }
#endif
  if (request == 5U || (request == 0U && g_gateway_peer_probe_json != NULL &&
                       (uint32_t)(now - peer_probe_tick) >= 10000U)) {
    telemetryFree(g_gateway_peer_probe_json);
    g_gateway_peer_probe_json = NULL;
    g_gateway_peer_probe_request = 0U;
  } else if (((request >= 1U && request <= 4U) || (request == 6U || request == 7U)) && g_router.r != NULL) {
    static const char *const peers[] = {"GS", "AB", "VB", "DAQ"};
    g_gateway_peer_probe_result = SEDS_IO;
#ifdef TELEMETRY_USE_TLSF
    /* The JSON export allocates scratch internally; guard that too. */
    if (!telemetry_tlsf_admit(10240U, 2048U)) {
      g_gateway_peer_probe_request = 0U;
      return;
    }
#else
    /* This diagnostic is qualified only with the TLSF memory probe. */
    g_gateway_peer_probe_request = 0U;
    return;
#endif
    if (g_gateway_peer_probe_json == NULL)
      g_gateway_peer_probe_json = telemetry_can_tx_allocate(2048U);
    if (g_gateway_peer_probe_json != NULL) {
      g_gateway_peer_probe_json[0] = '\0';

      if (request == 6U) {
        g_gateway_peer_probe_result = seds_router_export_memory_layout(
            g_router.r, g_gateway_peer_probe_json, 2048U);
      } else if (request == 7U) {
        g_gateway_peer_probe_result = seds_router_export_topology(
            g_router.r, g_gateway_peer_probe_json, 2048U);
      } else {
        const char *peer = peers[request - 1U];
        g_gateway_peer_probe_result = seds_router_export_client_stats(
            g_router.r, peer, strlen(peer), g_gateway_peer_probe_json, 2048U);
      }

    }
    peer_probe_tick = now;
    g_gateway_peer_probe_request = 0U;
  }
#ifdef GATEWAY_HIL_DIAGNOSTICS
  if (g_gateway_hil_snapshot_request == 0U || g_router.r == NULL) {
    return;
  }

  g_gateway_hil_snapshot_ready = 0U;

  g_gateway_hil_topology_result = seds_router_export_topology(
      g_router.r, g_gateway_hil_topology, sizeof(g_gateway_hil_topology));
  g_gateway_hil_runtime_result = seds_router_export_runtime_stats(
      g_router.r, g_gateway_hil_runtime, sizeof(g_gateway_hil_runtime));

  g_gateway_hil_snapshot_request = 0U;
  g_gateway_hil_snapshot_ready = 1U;
#endif
}

void telemetry_hil_capture_requested_snapshot(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return;
#endif
  telemetry_hil_capture_requested_snapshot_locked();
#ifdef TELEMETRY_ENABLED
  (void)telemetry_router_leave();
#endif
}


/* Router microseconds: board_now_us() in node_now_since_ms's epoch. */
static uint64_t node_now_since_us(void) {
  return board_now_us() - g_router.start_time * 1000ULL;
}

/* A board_now_us() stamp on the router clock (us). */
static uint64_t telemetry_router_us(uint64_t board_us) {
  return board_us - g_router.start_time * 1000ULL;
}

static uint64_t node_now_since_ms(void *user) {
  (void)user;
  const RouterState s = g_router;
  const uint64_t now = tx_raw_now_ms_locked();
  /* Construction and initial maintenance also need an advancing clock. */
  return now - s.start_time;
}

static SedsResult tx_send_with_priority(const uint8_t *bytes, size_t len,
                                        uint8_t priority, void *user) {
  HAL_StatusTypeDef status = HAL_ERROR;
  (void)user;

  if (!bytes || len == 0U) {
    return SEDS_BAD_ARG;
  }
  HAL_GPIO_TogglePin(GREEN_LED_GPIO_Port, GREEN_LED_Pin);

#ifdef SEDS_FIRMWARE_SIM_TEST
  if (sim_probe_packed_data_type(bytes, len) == (uint32_t)SEDS_DT_VALVE_COMMAND) {
    g_sim_can_valve_command_tx_count++;
  }
#endif

  const uint32_t can_id =
      board_can_arbitration_id(bytes, len, priority,
          sim_probe_packed_data_type(bytes, len), (uint32_t)SEDS_DT_HEARTBEAT, 0x004U);
  if (priority == 254U) can_tx_queue_watch_next();
  status = can_bus_send_large(bytes, len, can_id);
  /* A send refused before the queue (recovery) must not leave the watch
   * armed for the next unrelated packet. */
  if (priority == 254U) can_tx_queue_watch_disarm();
  if (status == HAL_OK) {
    sim_probe_observe_can_tx(bytes, len);
    return SEDS_OK;
  }

  return SEDS_IO;
}

SedsResult tx_send(const uint8_t *bytes, size_t len, void *user) {
  return tx_send_with_priority(bytes, len, 0U, user);
}


#ifdef TELEMETRY_BOARD_LINK_UART
static SedsResult board_link_tx_send(const uint8_t *bytes, size_t len, void *user) {
  return board_link_uart_tx_send(bytes, len, user);
}
#endif

static void telemetry_can_rx(const uint8_t *data, size_t len, void *user) {
  (void)user;
  gateway_status_observe(GW_STATUS_CAN_RX, data, len,
                         SEDS_DT_UMBILICAL_STATUS, tx_time_get());
  sim_probe_observe_packed(data, len);
#ifdef SEDS_FIRMWARE_SIM_TEST
  g_sim_can_rx_callback_count++;
  g_sim_can_last_data_type = sim_probe_packed_data_type(data, len);
  g_sim_can_last_source_address = sim_probe_packed_source_address(data, len);
  if (g_sim_can_last_data_type == (uint32_t)SEDS_DT_UMBILICAL_STATUS) {
    g_sim_can_umbilical_status_count++;
    g_sim_gateway_pilot_open_status++;
  }
  if (g_sim_can_last_data_type == (uint32_t)SEDS_DT_HEARTBEAT) {
    const uint32_t bit = sim_probe_peer_bit_packed(data, len);
    g_sim_can_heartbeat_count++;
    g_sim_can_heartbeat_ingress_mask |= bit;
    if (bit == 0U) {
      g_sim_can_heartbeat_unrecognized++;
    }
  }
#endif
  /* Tag CAN as the ingress side. Relay mode forwards the original packed wire
   * image to UART and excludes the source side, preventing bridge echoes. */
  rx_asynchronous(data, len);
}

#ifdef TELEMETRY_BOARD_LINK_UART
static void telemetry_board_link_rx_locked(const uint8_t *data, size_t len, void *user) {
  (void)user;

#ifdef TELEMETRY_ENABLED
  SedsResult result = SEDS_OK;

  if (!data || len == 0U) {
    return;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return;
  }

  if (g_board_link_side_id >= 0) {

    result = seds_router_receive_packed_from_side(
        g_router.r, (uint32_t)g_board_link_side_id, data, len);
  } else {

    result = seds_router_receive_packed(g_router.r, data, len);
  }

  if (result != SEDS_OK) {
    telemetry_signal_deserialize_failure();
  } else {
    g_telemetry_discovery_seen = 1U;
  }
#else
  (void)data;
  (void)len;
#endif
}

static void telemetry_board_link_rx(const uint8_t *data, size_t len, void *user) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return;
#endif
  telemetry_board_link_rx_locked(data, len, user);
#ifdef TELEMETRY_ENABLED
  (void)telemetry_router_leave();
#endif
}

#endif

#ifdef TELEMETRY_USE_TLSF
volatile uint32_t g_gateway_cached_checks;
volatile uint32_t g_gateway_cached_denied;
static UNUSED_FUNCTION bool gateway_admission_probe(size_t additional, size_t largest, uint32_t work) {
  if (work == SEDS_MEMORY_WORK_CACHED_TRANSIT) {
    ++g_gateway_cached_checks;
    const bool allowed = telemetry_tlsf_admit_cached_transit(additional, largest);
    if (!allowed) ++g_gateway_cached_denied;
    return allowed;
  }
  if (work == SEDS_MEMORY_WORK_SMALL_PROTECTED)
    return telemetry_tlsf_admit_small_protected(additional, largest);
  return telemetry_tlsf_admit(additional, largest);
}
#endif

volatile uint32_t g_gateway_can_rx_handoff_fail;
volatile int32_t g_gateway_can_rx_handoff_last;
volatile uint32_t g_gateway_can_admission_fail;
volatile uint32_t g_gateway_can_queue_fail;
volatile uint32_t g_gateway_can_rejected_free;
volatile uint32_t g_gateway_can_rejected_additional;
volatile uint32_t g_gateway_can_rejected_largest;
volatile uint32_t g_gateway_can_rejected_word0;
volatile uint32_t g_gateway_can_rejected_word1;
volatile uint32_t g_gateway_can_rejected_word2;
volatile uint32_t g_gateway_can_rejected_word3;
volatile uint32_t g_gateway_queue_service_fail;
volatile int32_t g_gateway_queue_service_last;

static void rx_asynchronous_locked(const uint8_t *bytes, size_t len) {
#ifndef TELEMETRY_ENABLED
  (void)bytes;
  (void)len;
  return;
#else
  SedsResult result = SEDS_OK;

  if (!bytes || len == 0U) {
    return;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return;
  }

#ifdef TELEMETRY_USE_TLSF
  /* The SDK's ordinary frame estimate is2048+3*len, plus the unchanged
   *4096-byte reserve. A fixed6144-byte threshold missed49-byte frames with
   *6164 bytes free: they need6291. Release retired DMA, then at most one
   * bounded old-queue pass before the single side-aware decode below. The
   * SDK still makes the final admission decision; no decoded frame is replayed. */
  const size_t required_headroom = len > (SIZE_MAX - 6144U) / 3U ?
      SIZE_MAX : 6144U + 3U * len;
  if (telemetry_tlsf_available_bytes() < required_headroom) {
    telemetry_uart_process();
    if (telemetry_tlsf_available_bytes() < required_headroom)
      (void)process_all_queues_timeout(1U);
  }
#endif

  const size_t admission_before = seds_memory_admission_rejected();

  /* Foreground reassembly hands ownership to the bounded network RX queue.
   * Do not route/dispatch each CAN packet while the hardware ring waits.
   * Side transport decoding still happens here so template-dependent frames
   * remain in wire order; canonical packets are scheduled by network priority. */
  if (g_can_side_id >= 0) {

    result = seds_router_rx_packed_packet_to_queue_from_side(
        g_router.r, (uint32_t)g_can_side_id, bytes, len);
  } else {

    result = seds_router_rx_packed_packet_to_queue(g_router.r, bytes, len);
  }

  if (result != SEDS_OK) {
    ++g_gateway_can_rx_handoff_fail;
    if (seds_memory_admission_rejected() != admission_before) {
      ++g_gateway_can_admission_fail;
      /* Capture a bounded header sample; no allocation or decoding in the
       * handoff. Values are read-only debugger/simulator diagnostics. */
      uint32_t words[4] = {0};
      memcpy(words, bytes, len < sizeof(words) ? len : sizeof(words));
      g_gateway_can_rejected_word0 = words[0];
      g_gateway_can_rejected_word1 = words[1];
      g_gateway_can_rejected_word2 = words[2];
      g_gateway_can_rejected_word3 = words[3];
#ifdef TELEMETRY_USE_TLSF
      g_gateway_can_rejected_free = g_gateway_admission_last_free;
      g_gateway_can_rejected_additional = g_gateway_admission_last_additional;
      g_gateway_can_rejected_largest = g_gateway_admission_last_largest;
#endif
    } else {
      ++g_gateway_can_queue_fail;
    }
    g_gateway_can_rx_handoff_last = result;
    telemetry_signal_deserialize_failure();
  } else {
    g_telemetry_discovery_seen = 1U;
  }
#endif
}

void rx_asynchronous(const uint8_t *bytes, size_t len) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return;
#endif
  rx_asynchronous_locked(bytes, len);
#ifdef TELEMETRY_ENABLED
  (void)telemetry_router_leave();
#endif
}


static UNUSED_FUNCTION void rx_synchronous_locked(const uint8_t *bytes, size_t len) {
#ifndef TELEMETRY_ENABLED
  (void)bytes;
  (void)len;
  return;
#else
  if (!bytes || len == 0U) {
    return;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return;
  }

  if (g_can_side_id >= 0) {

    (void)(can_bus_current_rx_us() != 0U
        ? seds_router_receive_packed_from_side_at(g_router.r, (uint32_t)g_can_side_id, bytes, len,
                                                  telemetry_router_us(can_bus_current_rx_us()))
        : seds_router_receive_packed_from_side(g_router.r, (uint32_t)g_can_side_id, bytes, len));
  } else {

    (void)seds_router_receive_packed(g_router.r, bytes, len);
  }

#endif
}

static UNUSED_FUNCTION void rx_synchronous(const uint8_t *bytes, size_t len) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return;
#endif
  rx_synchronous_locked(bytes, len);
#ifdef TELEMETRY_ENABLED
  (void)telemetry_router_leave();
#endif
}


static void telemetry_update_network_health(SedsRouter *router) {
#if defined(SEDS_FIRMWARE_SIM_TEST) && defined(TELEMETRY_USE_TLSF)
  /* Qualification snapshots are infrequent; packet admission stays bounded. */
  extern void telemetry_memory_profile_sample(void);
  static uint32_t last_sample_ms;
  const uint32_t now_ms = HAL_GetTick();
  if ((uint32_t)(now_ms - last_sample_ms) >= 1000U) {
    last_sample_ms = now_ms;
    telemetry_memory_profile_sample();
  }
#endif
#ifdef SEDS_ENABLE_COMPACT_PACKET_STORE
  (void)seds_packet_store_stats(&g_gateway_packet_store_stats);
#endif
  uint64_t network_time_ms = 0ULL;
  if (seds_router_get_network_time_ms(router, &network_time_ms) == SEDS_OK) {
    g_telemetry_timesync_valid = 1U;
  }
  if (g_telemetry_discovery_seen != 0U &&
      g_telemetry_timesync_valid != 0U) {
    g_telemetry_network_ready = 1U;
  }
}

static SedsResult telemetry_poll_timesync_locked(void) {
#ifndef TELEMETRY_ENABLED
  return SEDS_OK;
#else
  if (init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  {
    const uint8_t *can_sent;
    size_t can_sent_len;
    uint64_t can_sent_us;
    if (g_can_side_id >= 0 && can_tx_queue_take_watched_sent(&can_sent, &can_sent_len, &can_sent_us)) {
      (void)seds_router_note_frame_sent(g_router.r, (uint32_t)g_can_side_id, can_sent, can_sent_len,
                                        telemetry_router_us(can_sent_us));
    }
  }
  telemetry_retry_safety_locked();
  const SedsResult result = seds_router_poll_timesync(g_router.r, NULL);
  telemetry_update_network_health(g_router.r);

  return result;
#endif
}

SedsResult telemetry_poll_timesync(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = telemetry_poll_timesync_locked();
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult telemetry_announce_discovery_locked(void) {
#ifndef TELEMETRY_ENABLED
  return SEDS_OK;
#else
  if (init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result = seds_router_announce_discovery(g_router.r);

  return result;
#endif
}

SedsResult telemetry_announce_discovery(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = telemetry_announce_discovery_locked();
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult telemetry_poll_discovery_locked(void) {
#ifdef TELEMETRY_ENABLED
  if (g_router.r) board_health_poll(g_router.r);
#endif

#ifndef TELEMETRY_ENABLED
  return SEDS_OK;
#else
  if (init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  bool did_queue = false;

  /* Cadence polling advertises routes, not schema. Publish the complete local
   * catalog once after startup so existing relays learn newly added types.
   * Leave queue processing running between bounded retries on queue pressure. */
  const uint64_t now = tx_raw_now_ms_locked();
  if (now >= g_discovery_schema_retry_ms) {
    if (!g_discovery_schema_announced) {
      g_discovery_schema_retry_ms = now + 1000ULL;
      if (seds_router_announce_discovery(g_router.r) == SEDS_OK) {
        g_discovery_schema_announced = 1U;
      }
    }
  }
  board_commissioning_service();
  (void)flight_state_cache_poll(g_router.r);
  const SedsResult result = seds_router_poll_discovery(g_router.r, &did_queue);
  if (result == SEDS_OK) {
    sim_probe_emit_heartbeat(g_router.r, telemetry_now_ms());
  }
  telemetry_update_network_health(g_router.r);

  return result;
#endif
}

SedsResult telemetry_poll_discovery(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = telemetry_poll_discovery_locked();
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}

static SedsResult Board_Recovery_handler(const SedsPacketView *packet, void *user);

static const SedsLocalEndpointDesc locals[] = {
      {
          .endpoint = SEDS_EP_BOARD_RECOVERY,
          .packet_handler = Board_Recovery_handler,
          .packed_handler = NULL,
          .user = NULL,
      },
};

static SedsResult init_telemetry_router_locked(void) {
#ifndef TELEMETRY_ENABLED
  return SEDS_OK;
#else
  SedsRouter *r = NULL;
  SedsResult result = SEDS_OK;
  int32_t uart_side_id = -1;
#ifdef TELEMETRY_BOARD_LINK_UART
  int32_t board_link_side_id = -1;
#endif

  if (g_router.created && g_router.r) {
    return SEDS_OK;
  }

  if (!g_can_rx_subscribed) {
    if (can_bus_subscribe_rx(telemetry_can_rx, NULL) == HAL_OK) {
      g_can_rx_subscribed = 1U;
    } else {
      printf("Error: can_bus_subscribe_rx failed\r\n");
    }
  }

#ifdef TELEMETRY_BOARD_LINK_UART
  if (!g_board_link_rx_subscribed) {
    if (board_link_uart_subscribe_rx(telemetry_board_link_rx, NULL) == HAL_OK) {
      g_board_link_rx_subscribed = 1U;
    } else {
      printf("Error: board_link_uart_subscribe_rx failed\r\n");
    }
  }
#endif

  /* Gateway is a true two-sided SEDSNet bridge. Each physical receiver passes
   * its side id to the router, which preserves the packed frame and never
   * forwards it back to its ingress side. Endpoint reachability is learned by
   * discovery; the gateway must not advertise remote endpoints as local. */
#ifdef TELEMETRY_USE_TLSF
#ifdef GATEWAY_CACHED_TRANSIT_ADMISSION
  seds_set_memory_admission_probe_v2(gateway_admission_probe);
#else
  seds_set_memory_admission_probe(telemetry_tlsf_admit);
#endif
#endif
#ifdef SEDS_ENABLE_COMPACT_PACKET_STORE
  (void)board_packet_store_init();
  if (g_gateway_packet_store_init_result != SEDS_OK) {
    printf("Error: compact packet arena does not fit allocator pool\r\n");
    return SEDS_IO;
  }
#endif
  /* A bridge owns downstream replay after accepting a frozen parent.
   * Match GS/RF so one lost child receipt can recover inside the 500 ms
   * control target, retaining the existing 4.5-second delivery window. */
  SedsRuntimeTuningConfig tuning;
  result = seds_get_runtime_tuning_config(&tuning);
  if (result != SEDS_OK) return result;
  tuning.reliable_retransmit_ms = 250U;
  tuning.reliable_max_retries = 17U;
  result = seds_set_runtime_tuning_config(&tuning);
  if (result != SEDS_OK) return result;
  /* CoreLib's read-modify-write of the same tuning (docs/corelib.md):
   * payload_compress_threshold = SIZE_MAX and batch_max_delay_ms = 0.
   * Never try zstd payload compression on transmit: ZSTD_compress keeps a
   * 3.8 KiB context on the calling stack and then mallocs a workspace of at
   * least 18.9 KiB from the newlib heap, which here has 1,104 B free, so
   * every attempt failed after spending ~4.5 KiB of the router thread's stack
   * and the payload went out uncompressed anyway. SEDSnet 11 delta batching
   * stays off on this board: data frames leave at once, as with 10.0.x. The
   * firmware is also built without SEDSNET_BATCH_DELTA
   * (cmake/sedsnet_fetch.cmake); 0 is the off value. */
  if (seds_core_tuning_no_batch(true) != SEDS_CORE_OK) return SEDS_ERR;

  /* Keep one clock origin through construction and initial queue service. */
  g_router.start_time = tx_raw_now_ms_locked();
  r = seds_router_new(node_now_since_ms, NULL, locals, sizeof(locals)/sizeof(locals[0]));
  seds_set_clock_us(node_now_since_us);
  if (!r) {
    printf("Error: failed to create router\r\n");
    g_router.r = NULL;
    g_router.created = 0U;
    g_can_side_id = -1;
#ifdef TELEMETRY_BOARD_LINK_UART
    g_board_link_side_id = -1;
#endif
    telemetry_uart_set_side_id(-1);
    return SEDS_ERR;
  }

  if (seds_router_set_preferred_discovery_master(r, "GS", 2U) != SEDS_OK) {
    printf("Error: failed to prefer GroundStation discovery master\r\n");
    seds_router_free(r);
    return SEDS_ERR;
  }

  g_can_side_id = seds_router_add_side_packed_profile_with_priority(
      r, "can", 3U, tx_send_with_priority, NULL, false,
      SEDS_SIDE_TRANSPORT_PROFILE_IPV6_LIKE, BOARD_CAN_MAX_FRAME_BYTES, 0U,
      BOARD_SIDE_TRANSPORT_TEMPLATES);
  if (g_can_side_id < 0) {
    printf("Error: failed to add CAN side: %ld\r\n", (long)g_can_side_id);
    g_can_side_id = -1;
  }
  if (g_can_side_id >= 0) {
    /* SEDSnet 9 path scheduling: the CAN link's rate and one-way latency
     * (sedsnet_link_estimate.h); measurement refines both. */
    (void)seds_router_set_side_link_estimate(
        r, g_can_side_id, SEDSNET_LINK_CAN_FD_RATE_BPS(BOARD_CAN_NOMINAL_BIT_RATE),
        SEDSNET_LINK_CAN_LATENCY_US);
  }

  /* Pico-Fi's polled transport owns delivery on this constrained hop. Enabling
   * SEDSNet hop ACKs here and at GroundStation saturates the UART queue and
   * fragments Gateway's small pool under normal discovery traffic. */
  uart_side_id = seds_router_add_side_packed_profile(
      r, "uart", 4U, telemetry_uart_tx_send, NULL, false,
      SEDS_SIDE_TRANSPORT_PROFILE_IPV6_LIKE, GATEWAY_UART_MAX_FRAME_BYTES,
      0U, GATEWAY_SIDE_TRANSPORT_TEMPLATES);
  telemetry_uart_set_side_id(uart_side_id);
  if (uart_side_id >= 0) telemetry_uart_set_sedsnet_integrity();
  if (uart_side_id < 0) {
    printf("Error: failed to add UART side: %ld\r\n", (long)uart_side_id);
    telemetry_uart_set_side_id(-1);
  }
  if (uart_side_id >= 0) {
    /* SEDSnet 9 path scheduling: GATEWAY_PICO_UART_BAUD_RATE (1 Mbaud) 8N1 to
     * Pico-Fi, which bridges the frames to the GroundStation over Ethernet:
     * about 2 ms beyond serialization. */
    (void)seds_router_set_side_link_estimate(r, uart_side_id,
                                             SEDSNET_LINK_UART_RATE_BPS(GATEWAY_PICO_UART_BAUD_RATE),
                                             2000U);
  }

#ifdef TELEMETRY_BOARD_LINK_UART
  board_link_side_id =
      seds_router_add_side_packed(r, "board-link-uart", 5U, board_link_tx_send, NULL, true);
  g_board_link_side_id = board_link_side_id;
  if (board_link_side_id < 0) {
    printf("Error: failed to add board-link UART side: %ld\r\n", (long)board_link_side_id);
    g_board_link_side_id = -1;
  }
  if (board_link_side_id >= 0) {
    /* LPUART1 at 209700 baud 8N1 (main.c MX_LPUART1_UART_Init). */
    (void)seds_router_set_side_link_estimate(r, board_link_side_id,
                                             SEDSNET_LINK_UART_RATE_BPS(209700U),
                                             SEDSNET_LINK_UART_LATENCY_US);
  }
#endif

#ifdef TELEMETRY_BOARD_LINK_UART
  if (g_can_side_id < 0 || uart_side_id < 0 || board_link_side_id < 0) {
#else
  if (g_can_side_id < 0 || uart_side_id < 0) {
#endif
    printf("Error: relay requires configured CAN/UART sides\r\n");
    seds_router_free(r);
    g_router.r = NULL;
    g_router.created = 0U;
    g_can_side_id = -1;
#ifdef TELEMETRY_BOARD_LINK_UART
    g_board_link_side_id = -1;
#endif
    telemetry_uart_set_side_id(-1);
    return SEDS_ERR;
  }

  result = telemetry_configure_timesync_locked(r);
  if (result != SEDS_OK) {
    printf("Error: failed to configure telemetry timesync: %d\r\n", (int)result);
    seds_router_free(r);
    g_router.r = NULL;
    g_router.created = 0U;
    g_can_side_id = -1;
#ifdef TELEMETRY_BOARD_LINK_UART
    g_board_link_side_id = -1;
#endif
    telemetry_uart_set_side_id(-1);
    return result;
  }

  result = ota_stream_init(r);
  if (result != SEDS_OK) {
    printf("Error: failed to bind OTA stream: %d\r\n", (int)result);
    seds_router_free(r);
    g_router.r = NULL;
    g_router.created = 0U;
    return result;
  }

  /* The normal poll loop sends the initial schema after link startup. */

  g_discovery_schema_announced = 0U;
  g_discovery_schema_retry_ms = 0ULL;
  result = flight_state_cache_init(r);
  if (result != SEDS_OK) {
    seds_router_free(r);
    return result;
  }
  /* The network time epoch never falls below the persisted recovery floor's. */
  result = board_recovery_restore_time_epoch(r);
  if (result != SEDS_OK) {
    seds_router_free(r);
    return result;
  }
  /* Publish only a complete router. RX and lazy producers share its mutex. */
  board_recovery_transport_set_router(r);
  g_router.r = r;
  g_router.created = 1U;
  return SEDS_OK;
#endif
}
SedsResult init_telemetry_router(void)
{
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result;
#ifdef TELEMETRY_ENABLED
  const uint32_t now_ms = (uint32_t)tx_raw_now_ms_locked();
  if (g_router.created && g_router.r) {
    result = SEDS_OK;
  } else if (g_router_retry_after_ms != 0U &&
             (int32_t)(now_ms - g_router_retry_after_ms) < 0) {
    result = SEDS_IO;
  } else {
    result = init_telemetry_router_locked();
    if (result == SEDS_OK) {
      g_router_retry_after_ms = 0U;
    } else {
      g_router_retry_after_ms = now_ms + TELEMETRY_ROUTER_RETRY_MS;
      if (g_router_retry_after_ms == 0U) g_router_retry_after_ms = 1U;
    }
  }
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#else
  result = init_telemetry_router_locked();
#endif
  return result;
}


static SedsResult Board_Recovery_handler(const SedsPacketView *packet, void *user)
{
  (void)user;
  return board_recovery_handle(g_router.r, packet, SEDS_EP_BOARD_RECOVERY,
      (uint32_t)(((uint64_t)tx_time_get() * 1000U) / TX_TIMER_TICKS_PER_SECOND));
}




static inline SedsElemKind guess_kind_from_elem_size(size_t elem_size) {
  if (elem_size == 4U || elem_size == 8U) {
    return SEDS_EK_FLOAT;
  }
  return SEDS_EK_UNSIGNED;
}

static SedsResult log_telemetry_synchronous_locked(SedsDataType data_type, const void *data,
                                     size_t element_count, size_t element_size) {
#ifdef TELEMETRY_ENABLED
  if (!data || element_count == 0U || element_size == 0U) {
    return SEDS_BAD_ARG;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result = seds_router_log_typed(
      g_router.r, data_type, data, element_count, element_size,
      guess_kind_from_elem_size(element_size));

  return result;
#else
  (void)data_type;
  print_data_no_telem((void *)data, element_count * element_size);
  return SEDS_OK;
#endif
}

SedsResult log_telemetry_synchronous(SedsDataType data_type, const void *data,
                                     size_t element_count, size_t element_size) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = log_telemetry_synchronous_locked(data_type, data, element_count, element_size);
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult log_telemetry_asynchronous_locked(SedsDataType data_type, const void *data,
                                      size_t element_count, size_t element_size) {
#ifdef TELEMETRY_ENABLED
  if (!data || element_count == 0U || element_size == 0U) {
    return SEDS_BAD_ARG;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result = seds_router_log_queue_typed(
      g_router.r, data_type, data, element_count, element_size,
      guess_kind_from_elem_size(element_size));

  return result;
#else
  (void)data_type;
  print_data_no_telem((void *)data, element_count * element_size);
  return SEDS_OK;
#endif
}

SedsResult log_telemetry_asynchronous(SedsDataType data_type, const void *data,
                                      size_t element_count, size_t element_size) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = log_telemetry_asynchronous_locked(data_type, data, element_count, element_size);
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult log_telemetry_string_asynchronous_locked(SedsDataType data_type, const char *str) {
#ifdef TELEMETRY_ENABLED
  if (!str) {
    return SEDS_BAD_ARG;
  }

  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result =
      seds_router_log_string_ex(g_router.r, data_type, str, strlen(str), NULL, 1);

  return result;
#else
  (void)data_type;
  (void)str;
  return SEDS_OK;
#endif
}

SedsResult log_telemetry_string_asynchronous(SedsDataType data_type, const char *str) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = log_telemetry_string_asynchronous_locked(data_type, str);
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult dispatch_tx_queue_locked(void) {
#ifndef TELEMETRY_ENABLED
  return SEDS_OK;
#else
  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result = seds_router_process_tx_queue(g_router.r);

  return result;
#endif
}

SedsResult dispatch_tx_queue(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = dispatch_tx_queue_locked();
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult process_rx_queue_locked(void) {
#ifndef TELEMETRY_ENABLED
  return SEDS_OK;
#else
  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result = seds_router_process_rx_queue(g_router.r);

  return result;
#endif
}

SedsResult process_rx_queue(void) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = process_rx_queue_locked();
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult dispatch_tx_queue_timeout_locked(uint32_t timeout_ms) {
#ifndef TELEMETRY_ENABLED
  (void)timeout_ms;
  return SEDS_OK;
#else
  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result =
      seds_router_dispatch_tx_queue_with_timeout(g_router.r, timeout_ms);

  return result;
#endif
}

SedsResult dispatch_tx_queue_timeout(uint32_t timeout_ms) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = dispatch_tx_queue_timeout_locked(timeout_ms);
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult process_rx_queue_timeout_locked(uint32_t timeout_ms) {
#ifndef TELEMETRY_ENABLED
  (void)timeout_ms;
  return SEDS_OK;
#else
  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result =
      seds_router_process_rx_queue_with_timeout(g_router.r, timeout_ms);

  return result;
#endif
}

SedsResult process_rx_queue_timeout(uint32_t timeout_ms) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = process_rx_queue_timeout_locked(timeout_ms);
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}


static SedsResult process_all_queues_timeout_locked(uint32_t timeout_ms) {
#ifndef TELEMETRY_ENABLED
  (void)timeout_ms;
  return SEDS_OK;
#else
  if (!g_router.r && init_telemetry_router() != SEDS_OK) {
    return SEDS_ERR;
  }

  const SedsResult result =
      seds_router_drain_queues_with_timeout(g_router.r, timeout_ms);

  if (result != SEDS_OK) {
    ++g_gateway_queue_service_fail;
    g_gateway_queue_service_last = result;
  }
  return result;
#endif
}

SedsResult process_all_queues_timeout(uint32_t timeout_ms) {
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_enter()) return SEDS_BAD_ARG;
#endif
  SedsResult result = process_all_queues_timeout_locked(timeout_ms);
#ifdef TELEMETRY_ENABLED
  if (!telemetry_router_leave() && result == SEDS_OK) return SEDS_ERR;
#endif
  return result;
}

/* Router receive/transmit queue depths in packets. The SDK copy is
 * allocation-free and walks only the bounded queues. */
void telemetry_router_queue_depth(uint32_t *rx, uint32_t *tx) {
  uint32_t words[3] = {0U, 0U, 0U};
#ifdef TELEMETRY_ENABLED
  if (g_router.r && telemetry_router_enter()) {
    if (seds_router_copy_queue_counters(g_router.r, words, 3U) < 3) {
      words[1] = 0U;
      words[2] = 0U;
    }
    (void)telemetry_router_leave();
  }
#endif
  if (rx) *rx = words[1];
  if (tx) *tx = words[2];
}

uint32_t telemetry_router_rx_backlog(void) {
  uint32_t rx = 0U;
  telemetry_router_queue_depth(&rx, NULL);
  return rx;
}

/* Changes whenever the UART or CAN egress queue accepts a packet: UART
 * enqueues, plus CAN packets queued or already handed to the controller. */
uint32_t telemetry_egress_count(void) {
  extern volatile uint32_t g_gateway_uart_tx_enqueued;
  extern volatile uint32_t g_can_tx_submitted;
  extern volatile uint32_t g_can_tx_pending;
  return g_gateway_uart_tx_enqueued + g_can_tx_submitted + g_can_tx_pending;
}


/* The error log is CoreLib LOG (docs/corelib.md), bound to this board's
 * router, mutex, stdout and SEDS_DT_TELEMETRY_ERROR by board_corelib_port.h.
 * These are the board's names for it. */
SedsResult log_error_asynchronous(const char *fmt, ...) {
#ifndef TELEMETRY_ENABLED
  (void)fmt;
  return SEDS_OK;
#else
  va_list args;
  SedsResult result;

  va_start(args, fmt);
  result = seds_core_log_error_v(true, fmt, args);
  va_end(args);
  return result;
#endif
}

SedsResult log_error_synchronous(const char *fmt, ...) {
#ifndef TELEMETRY_ENABLED
  (void)fmt;
  return SEDS_OK;
#else
  va_list args;
  SedsResult result;

  va_start(args, fmt);
  result = seds_core_log_error_v(false, fmt, args);
  va_end(args);
  return result;
#endif
}

SedsResult log_error_asyncronous(const char *fmt, ...) {
#ifndef TELEMETRY_ENABLED
  (void)fmt;
  return SEDS_OK;
#else
  va_list args;
  SedsResult result;

  va_start(args, fmt);
  result = seds_core_log_error_v(true, fmt, args);
  va_end(args);
  return result;
#endif
}

SedsResult log_error_syncronous(const char *fmt, ...) {
#ifndef TELEMETRY_ENABLED
  (void)fmt;
  return SEDS_OK;
#else
  va_list args;
  SedsResult result;

  va_start(args, fmt);
  result = seds_core_log_error_v(false, fmt, args);
  va_end(args);
  return result;
#endif
}

SedsResult print_telemetry_error(const int32_t error_code) {
#ifndef TELEMETRY_ENABLED
  (void)error_code;
  return SEDS_OK;
#else
  /* "Error: <SEDSnet's text>\r\n" on stdout. */
  return seds_core_print_error(error_code);
#endif
}

void die(const char *fmt, ...) {
  char buf[128];
  va_list args;

  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);

  while (1) {
    printf("FATAL: %s\r\n", buf);
    HAL_Delay(1000);
  }
}
