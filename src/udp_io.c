// Local UDP implementation.
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "udp_io.h"

#include "log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

_Static_assert(sizeof(rpb_cmd_t) == 36, "rpb_cmd_t size");
_Static_assert(sizeof(rpb_pad_t) == 16, "rpb_pad_t size");
_Static_assert(sizeof(rpb_telem_t) == 80, "rpb_telem_t size");

bool cmd_parse(const uint8_t *buf, size_t len, rpb_cmd_t *out)
{
	if(len != sizeof(rpb_cmd_t))
		return false;
	rpb_cmd_t c;
	memcpy(&c, buf, sizeof(c)); /* little-endian host (arm64), copy directly */
	if(c.magic != RPB_CMD_MAGIC || c.version != RPB_PROTOCOL_VERSION)
		return false;
	*out = c;
	return true;
}

bool cmd_receiver_open(CmdReceiver *rx, uint16_t port)
{
	memset(rx, 0, sizeof(*rx));
	rx->fd = socket(AF_INET, SOCK_DGRAM, 0);
	if(rx->fd < 0)
	{
		LOGE("udp", "socket() failed: %s", strerror(errno));
		return false;
	}
	int rcvbuf = 256 * 1024;
	setsockopt(rx->fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if(bind(rx->fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
	{
		LOGE("udp", "Cannot bind command port 127.0.0.1:%u: %s (is another rpbridge or simulator already running?)", port, strerror(errno));
		close(rx->fd);
		rx->fd = -1;
		return false;
	}
	fcntl(rx->fd, F_SETFL, fcntl(rx->fd, F_GETFL) | O_NONBLOCK);
	return true;
}

bool cmd_receiver_drain(CmdReceiver *rx, rpb_cmd_t *latest)
{
	bool got = false;
	uint8_t buf[512];
	for(;;)
	{
		ssize_t n = recv(rx->fd, buf, sizeof(buf), 0);
		if(n < 0)
		{
			if(errno == EINTR)
				continue;
			break; /* EAGAIN: queue drained */
		}
		rx->rx_packets++;
		rpb_cmd_t c;
		if(cmd_parse(buf, (size_t)n, &c))
		{
			*latest = c;
			got = true;
			rx->rx_valid++;
		}
		else
		{
			rx->rx_invalid++;
			if(rx->rx_invalid <= 5 || rp_log_verbosity() >= 1)
				LOGW("udp", "Dropped invalid command packet (%zd bytes; expected 36 bytes, magic RPBC, version %d)", n, RPB_PROTOCOL_VERSION);
		}
	}
	return got;
}

void cmd_receiver_close(CmdReceiver *rx)
{
	if(rx->fd >= 0)
		close(rx->fd);
	rx->fd = -1;
}

bool telem_sender_open(TelemSender *tx, uint16_t port)
{
	memset(tx, 0, sizeof(*tx));
	tx->port = port;
	tx->fd = socket(AF_INET, SOCK_DGRAM, 0);
	if(tx->fd < 0)
	{
		LOGE("udp", "socket() failed: %s", strerror(errno));
		return false;
	}
	fcntl(tx->fd, F_SETFL, fcntl(tx->fd, F_GETFL) | O_NONBLOCK);
	return true;
}

void telem_sender_send(TelemSender *tx, const rpb_telem_t *t)
{
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(tx->port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	ssize_t n = sendto(tx->fd, t, sizeof(*t), 0, (struct sockaddr *)&addr, sizeof(addr));
	if(n == (ssize_t)sizeof(*t))
		tx->tx_packets++;
	else
		tx->tx_errors++; /* fine if nobody is listening */
}

void telem_sender_close(TelemSender *tx)
{
	if(tx->fd >= 0)
		close(tx->fd);
	tx->fd = -1;
}
