// Local UDP: command receive (Python -> bridge) and telemetry send (bridge -> Python).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	int fd;
	uint64_t rx_packets;   /* packets received (including invalid ones) */
	uint64_t rx_valid;
	uint64_t rx_invalid;
} CmdReceiver;

typedef struct {
	int fd;
	uint16_t port;
	uint64_t tx_packets;
	uint64_t tx_errors;
} TelemSender;

/* Binds 127.0.0.1:port (non-blocking). Returns false if the port is in use (the port is not shared, to avoid receiving someone else's commands). */
bool cmd_receiver_open(CmdReceiver *rx, uint16_t port);
/* Reads all queued packets and keeps the last valid one; returns true if a valid command was received. */
bool cmd_receiver_drain(CmdReceiver *rx, rpb_cmd_t *latest);
void cmd_receiver_close(CmdReceiver *rx);

bool telem_sender_open(TelemSender *tx, uint16_t port);
void telem_sender_send(TelemSender *tx, const rpb_telem_t *t);
void telem_sender_close(TelemSender *tx);

/* Validates and decodes one command packet (length, magic, version). */
bool cmd_parse(const uint8_t *buf, size_t len, rpb_cmd_t *out);
