#pragma once

/*
 * LaunchCore configuration for gateway-board26 (LAUNCHCORE_CONFIG_FILE,
 * included first by launchcore/config.h). The bootloader and the application
 * are both built with it, so they agree on every value here.
 */

/* Bootloader version. Raise it with every bootloader release so a bundle
 * carrying the new bootloader is installed (LaunchCore compares it with the
 * running one). Boards built before LaunchCore 4 ran the default, 1. */
/* 2 was LaunchCore 4.0.0; 3 is 4.1.0 (flash ECC handling in the bootloader). */
#define LAUNCHCORE_BOOTLOADER_VERSION 3u

/* One bootloader, no first stage (LaunchCore 4 makes two copies the default,
 * docs/two_bootloader_copies.md there). The 32 KiB bootloader region of the
 * STM32G491 holds one ~21 KB signing bootloader; a first-stage page and two
 * 22 KiB copies need 46 KiB, so slot A would have to move (a wired re-flash
 * of every board) and give up 14 KiB of its ~32 KB free. The application also has the
 * delta receiver only (Core/Src/ota_stream.c), which never carries a
 * bootloader, so a second copy could not be updated over the air anyway.
 * See docs/launchcore-security.md. */
#define LAUNCHCORE_BOOTLOADER_COPIES 0
