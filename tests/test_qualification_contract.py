import json
import unittest
from pathlib import Path

import build
from router_lifecycle_fixture import function as actual_function


class QualificationContractTests(unittest.TestCase):
    def test_gateway_reclaims_oversized_can_reassembly_ram_for_allocator_recovery(self):
        root = Path(build.__file__).resolve().parent
        cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
        app = (root / "Core" / "Src" / "app_threadx.c").read_text(encoding="utf-8")
        hooks = (root / "Core" / "Src" / "telemetry_hooks.c").read_text(
            encoding="utf-8"
        )
        self.assertIn("CAN_BUS_REASM_MAX_BYTES=128", cmake)
        self.assertIn('GATEWAY_SEDSNET_EMERGENCY_POOL_SIZE "16384"', cmake)
        self.assertIn("sedsnet_emergency_pool_memory", app)
        self.assertIn("telemetry_set_emergency_byte_pool", app)
        self.assertIn("g_telemetry_alloc_emergency_recoveries++", hooks)
        self.assertIn("xSize >= 3072U", hooks)

    def test_gateway_telemetry_stack_has_profiled_headroom(self):
        root = Path(build.__file__).resolve().parent
        thread = (root / "Core" / "Src" / "telemetry_thread.c").read_text(
            encoding="utf-8"
        )
        build_script = (root / "build.py").read_text(encoding="utf-8")
        config = (
            root / "AZURE_RTOS" / "App" / "app_azure_rtos_config.h"
        ).read_text(encoding="utf-8")
        ioc = (root / "gateway_board.ioc").read_text(encoding="utf-8")
        self.assertIn("TELEMETRY_THREAD_STACK_SIZE (13U * 1024U)", thread)
        self.assertIn("TX_APP_MEM_POOL_SIZE                     65408", config)
        self.assertIn("TX_APP_MEM_POOL_SIZE=65408", ioc)
        self.assertIn("UX_DEVICE_APP_MEM_POOL_SIZE=20904", ioc)

        layout = json.loads((root / "sim/board.json").read_text())
        probes = {
            probe["name"]: probe
            for probe in layout["execution"]["memory_probes"]
        }
        # The linked full-system profile has a stable 1,984-byte low-water mark.
        # Guard below that observed value while retaining 1.5 KiB of headroom.
        self.assertEqual(probes["telemetry_stack_remaining"]["minimum"], 1536)
        # The acquisition thread never enters the router (LTC2990 values are
        # published by the telemetry worker); keep 1 KiB of its 4 KiB unused.
        self.assertEqual(probes["data_acq_stack_remaining"]["minimum"], 1024)

    def test_gateway_transports_v4_topology_packets_and_recovers_can(self):
        root = Path(build.__file__).resolve().parent
        uart_h = (root / "Core" / "Inc" / "telemetry_uart.h").read_text(
            encoding="utf-8"
        )
        uart_c = (root / "Core" / "Src" / "telemetry_uart.c").read_text(
            encoding="utf-8"
        )
        can = (root / "Core" / "Src" / "can_bus.c").read_text(encoding="utf-8")

        self.assertIn("#define TELEMETRY_UART_MAX_PAYLOAD 1024U", uart_h)
        self.assertIn("#define TELEMETRY_UART_QUEUE_DEPTH (TELEMETRY_UART_SMALL_DEPTH + TELEMETRY_UART_LARGE_DEPTH)", uart_c)
        self.assertIn("#define TELEMETRY_UART_RX_RING_DEPTH 8U", uart_c)
        self.assertNotIn("HAL_UART_Receive_IT", uart_c)
        self.assertNotIn("READ_REG(g_telemetry_uart.huart->Instance->RDR)", uart_c)
        self.assertIn("HAL_UARTEx_ReceiveToIdle_DMA", uart_c)
        self.assertNotIn("UART_RXDATA_FLUSH_REQUEST", uart_c)
        self.assertIn("can_bus_recover_if_bus_off", can)
        self.assertIn("can_tx_queue_submit", can)
        self.assertIn("HAL_FDCAN_AbortTxRequest", can)

    def test_full_runner_profiles_memory_and_linked_network(self):
        root = Path(build.__file__).resolve().parent
        runner = (root / "sim" / "run_full.py").read_text(encoding="utf-8")
        script = (root / "build.py").read_text(encoding="utf-8")

        self.assertIn('"profile"', runner)
        self.assertIn('"--sample-count", "20"', runner)
        self.assertEqual(runner.count('str(max(1000, layout["execution"]["virtual_time_ms"]))'), 2)
        self.assertIn('"--traffic-iterations", "1000000"', runner)
        self.assertIn('"bay"', runner)
        self.assertIn('"tx_probe": "fdcan_tx_ok"', runner)
        self.assertIn('"rx_probe": "fdcan_rx"', runner)
        self.assertIn('"host_nodes"', runner)
        self.assertIn('"groundstation"', runner)
        self.assertIn('"rocket_radio"', runner)
        self.assertIn('"fill_pico"', runner)
        self.assertIn('"GS_SIM_VALIDATE_VALVE_ROUNDTRIP": "1"', runner)
        self.assertIn('"GS_SIM_VALIDATE_SOAK_COMMANDS": "1" if ultra_soak else "0"', runner)
        self.assertIn("Valve command path remained alive during soak interval", runner)
        self.assertIn("Every ten-minute soak command returned an acknowledgement", runner)
        self.assertIn('"probe": "valve_commands_received", "minimum": 1', runner)
        self.assertIn("routed status ACK toward GroundStation", runner)
        self.assertIn('simulation_env["SEDS_FIRMWARE_SIM_TEST"] = "1"', runner)
        self.assertIn('run_live(command, "firmware simulation")', runner)
        self.assertIn('running ({int(now - started)}s elapsed)', runner)
        self.assertIn("Long-duration memory profile", script)
        self.assertIn("Network discovery and time sync", script)

    def test_layout_exposes_network_convergence(self):
        root = Path(build.__file__).resolve().parent
        layout = json.loads((root / "sim" / "board.json").read_text(encoding="utf-8"))
        self.assertLess(layout["execution"].get("memory_probe_warmup_samples", 0), layout["execution"]["sample_count"])
        probes = {
            probe["name"]: probe["symbol"]
            for probe in layout["execution"]["memory_probes"]
        }
        self.assertEqual(probes["network_ready"], "g_telemetry_network_ready")
        self.assertEqual(probes["discovery_seen"], "g_telemetry_discovery_seen")
        self.assertEqual(probes["timesync_valid"], "g_telemetry_timesync_valid")

        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(encoding="utf-8")
        for symbol in (
            "g_telemetry_network_ready",
            "g_telemetry_discovery_seen",
            "g_telemetry_timesync_valid",
        ):
            self.assertIn(symbol, telemetry)

    def test_shared_can_avoids_hop_retry_storms(self):
        root = Path(build.__file__).resolve().parent
        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(encoding="utf-8")
        cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("seds_router_add_side_packed_profile(", telemetry)
        self.assertIn("SEDS_SIDE_TRANSPORT_PROFILE_IPV6_LIKE", telemetry)
        can_bus = (root / "Core" / "Src" / "can_bus.c").read_text(encoding="utf-8")
        self.assertIn("can_tx_queue_submit", can_bus)
        self.assertNotIn("can_bus_wait_for_tx_slot", can_bus)
        self.assertNotIn("< (uint32_t)frag_cnt", can_bus)
        self.assertIn("BOARD_CAN_MAX_FRAME_BYTES CAN_TX_ALIGNED_FRAME_BYTES", telemetry)
        self.assertIn('SEDSNET_MAX_QUEUE_BUDGET "16384"', cmake)
        self.assertIn('SEDSNET_ENV_STARTING_QUEUE_SIZE "2048"', cmake)
        self.assertIn('SEDSNET_ENV_QUEUE_GROW_STEP "1.0"', cmake)

    def test_physical_bridge_preserves_the_packed_wire_image(self):
        root = Path(build.__file__).resolve().parent
        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(
            encoding="utf-8"
        )

        uart_ingress = telemetry.index("void telemetry_uart_handle_data")
        uart_ingest = telemetry.index(
            "seds_router_rx_packed_packet_to_queue_from_side(", uart_ingress
        )
        self.assertGreater(uart_ingest, uart_ingress)

        can_ingress = telemetry.index("static void telemetry_can_rx")
        local_can_ingest = telemetry.index("rx_asynchronous(data, len);", can_ingress)
        self.assertGreater(local_can_ingest, can_ingress)

        # SEDSNet owns route selection and preserves the packed reliability
        # envelope. The UART side advertises its real frame limit so SEDSNet
        # chunks large discovery/application packets instead of the driver
        # truncating or manually forwarding them.
        bridge = telemetry[uart_ingress: telemetry.index("static uint32_t telemetry_timesync_role")]
        self.assertNotIn("seds_pkt_pack", bridge)
        self.assertIn("seds_router_new(node_now_since_ms", telemetry)
        self.assertNotIn("Seds_RM_", telemetry)
        self.assertIn('r, "can", 3U, tx_send_with_priority, NULL, false', telemetry)
        self.assertIn('seds_router_add_side_packed_profile(\n      r, "uart"', telemetry)
        self.assertIn('r, "uart", 4U, telemetry_uart_tx_send, NULL, false,', telemetry)
        self.assertIn("GATEWAY_UART_MAX_FRAME_BYTES", telemetry)
        self.assertIn("SEDS_SIDE_TRANSPORT_PROFILE_IPV6_LIKE", telemetry)
        self.assertNotIn("tx_send(payload, len, NULL)", telemetry)
        self.assertNotIn("telemetry_uart_tx_send(data, len, NULL)", telemetry)
        self.assertNotIn("BridgeEchoMarker", telemetry)

    def test_gateway_uart_accepts_profiled_sedsnet_transport_envelopes(self):
        root = Path(build.__file__).resolve().parent
        uart = (root / "Core" / "Src" / "telemetry_uart.c").read_text(
            encoding="utf-8"
        )
        thread = (root / "Core" / "Src" / "telemetry_thread.c").read_text(
            encoding="utf-8"
        )
        start = uart.index("static void telemetry_uart_dispatch_data_payload(const uint8_t *payload, size_t payload_len) {")
        body = uart[start:uart.index("\nstatic void ", start + 1)]
        self.assertNotIn("seds_pkt_validate_packed", body)
        self.assertIn("telemetry_uart_dispatch_frame", body)
        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(encoding="utf-8")
        self.assertIn("seds_router_rx_packed_packet_to_queue_from_side", telemetry)


    def test_periodic_health_check_does_not_serialize_topology(self):
        root = Path(build.__file__).resolve().parent
        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(encoding="utf-8")
        self.assertNotIn("seds_router_export_topology_len", telemetry)
        self.assertIn("g_telemetry_discovery_seen = 1U", telemetry)

    def test_all_runtime_router_entry_is_serialized_across_threadx_tasks(self):
        root = Path(build.__file__).resolve().parent
        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(
            encoding="utf-8"
        )
        for function in (
            "telemetry_uart_handle_data",
            "rx_asynchronous",
            "log_telemetry_synchronous",
            "log_telemetry_asynchronous",
            "log_telemetry_string_asynchronous",
            "dispatch_tx_queue",
            "process_rx_queue",
            "dispatch_tx_queue_timeout",
            "process_rx_queue_timeout",
            "process_all_queues_timeout",
        ):
            body=actual_function(telemetry,function)
            self.assertLess(body.index('telemetry_router_enter()'),body.index(function+'_locked('),function)
            self.assertLess(body.index(function+'_locked('),body.index('telemetry_router_leave()'),function)
        unix_time=actual_function(telemetry,'telemetry_unix_ms')
        self.assertLess(unix_time.index('telemetry_router_enter()'),unix_time.index('telemetry_unix_ms_locked('))
        self.assertLess(unix_time.index('telemetry_unix_ms_locked('),unix_time.index('telemetry_router_leave()'))

    def test_hil_router_snapshot_is_one_shot_and_not_in_production_by_default(self):
        root = Path(build.__file__).resolve().parent
        build_script = (root / "build.py").read_text(encoding="utf-8")
        cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
        telemetry = (root / "Core" / "Src" / "telemetry.c").read_text(
            encoding="utf-8"
        )
        thread = (root / "Core" / "Src" / "telemetry_thread.c").read_text(
            encoding="utf-8"
        )
        self.assertIn("option(GATEWAY_HIL_DIAGNOSTICS", cmake)
        self.assertIn('"Expose one-shot SEDSNet topology/runtime snapshots for ST-Link diagnosis" OFF', cmake)
        self.assertIn("#ifdef GATEWAY_HIL_DIAGNOSTICS", telemetry)
        self.assertIn("g_gateway_hil_snapshot_request == 0U", telemetry)
        self.assertIn("seds_router_export_topology(", telemetry)
        self.assertNotIn("seds_router_export_topology_len", telemetry)
        self.assertIn("telemetry_hil_capture_requested_snapshot();", thread)
        self.assertIn("-DGATEWAY_HIL_DIAGNOSTICS=", build_script)

    def test_uart_bridge_preserves_discovery_under_backpressure(self):
        root = Path(build.__file__).resolve().parent
        uart = (root / "Core" / "Src" / "telemetry_uart.c").read_text(
            encoding="utf-8"
        )
        thread = (root / "Core" / "Src" / "telemetry_thread.c").read_text(
            encoding="utf-8"
        )
        self.assertIn("wire_ms + 50U", uart)
        self.assertIn("HAL_UART_Transmit_DMA", uart)
        flush = uart.split("static void telemetry_uart_flush_tx_queue", 1)[1]
        flush = flush.split("SedsResult telemetry_uart_init", 1)[0]
        self.assertNotIn("while (g_telemetry_uart.tx_count", flush)
        self.assertIn("if (g_telemetry_uart.tx_count", flush)
        self.assertIn("g_gateway_uart_tx_failures", uart)
        self.assertIn("g_gateway_uart_rx_dma_events", uart)
        self.assertIn("g_gateway_uart_rx_hw_errors", uart)
        self.assertIn("g_gateway_uart_rx_restarts_failed", uart)
        self.assertIn("g_gateway_uart_rx_ring_drops", uart)
        self.assertIn("g_gateway_telemetry_loop_count++", thread)

if __name__ == "__main__":
    unittest.main()
