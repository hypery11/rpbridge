// 本機 UDP：指令接收（Python → bridge）與遙測傳送（bridge → Python）。
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#pragma once

#include "rpb_protocol.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	int fd;
	uint64_t rx_packets;   /* 收到的封包（含無效） */
	uint64_t rx_valid;
	uint64_t rx_invalid;
} CmdReceiver;

typedef struct {
	int fd;
	uint16_t port;
	uint64_t tx_packets;
	uint64_t tx_errors;
} TelemSender;

/* 綁定 127.0.0.1:port（非阻塞）。埠被占用時回傳 false（不共用埠，避免收到別人的指令）。 */
bool cmd_receiver_open(CmdReceiver *rx, uint16_t port);
/* 讀出佇列中所有封包，保留最後一個有效的；有收到有效指令時回傳 true。 */
bool cmd_receiver_drain(CmdReceiver *rx, rpb_cmd_t *latest);
void cmd_receiver_close(CmdReceiver *rx);

bool telem_sender_open(TelemSender *tx, uint16_t port);
void telem_sender_send(TelemSender *tx, const rpb_telem_t *t);
void telem_sender_close(TelemSender *tx);

/* 驗證並解出一個指令封包（長度、magic、version）。 */
bool cmd_parse(const uint8_t *buf, size_t len, rpb_cmd_t *out);
