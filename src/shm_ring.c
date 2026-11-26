// Shared-memory frame ring writer.
// Write order (rpb_protocol.h): n = latest_seq + 1; slot = n % slot_count;
//   slot.seq = 0 -> write data and fields -> release barrier -> slot.seq = n -> header.latest_seq = n
// The header is a packed struct, so member addresses cannot be taken for atomics; fixed offsets are used instead (all 8/4-byte aligned).
// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "shm_ring.h"

#include "log.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>

_Static_assert(sizeof(rpb_shm_header_t) == RPB_SHM_HEADER_SIZE, "shm header size");
_Static_assert(sizeof(rpb_slot_header_t) == RPB_SHM_SLOT_HEADER_SIZE, "slot header size");
_Static_assert(offsetof(rpb_shm_header_t, flags) == 28, "flags offset");
_Static_assert(offsetof(rpb_shm_header_t, latest_seq) == 32, "latest_seq offset");
_Static_assert(offsetof(rpb_shm_header_t, writer_heartbeat_ns) == 40, "heartbeat offset");
_Static_assert(offsetof(rpb_slot_header_t, seq) == 0, "slot seq offset");

#define OFF_FLAGS 28
#define OFF_LATEST_SEQ 32
#define OFF_HEARTBEAT 40

/* macOS POSIX shm name length limit (PSHMNAMLEN) */
#define SHM_NAME_MAX 31

static inline uint64_t *u64_at(uint8_t *base, size_t off) { return (uint64_t *)(void *)(base + off); }
static inline uint32_t *u32_at(uint8_t *base, size_t off) { return (uint32_t *)(void *)(base + off); }

bool shm_ring_normalize_name(const char *in, char *out, size_t out_size)
{
	if(!in || !*in)
		return false;
	int n = snprintf(out, out_size, "%s%s", in[0] == '/' ? "" : "/", in);
	if(n <= 1 || (size_t)n >= out_size || n > SHM_NAME_MAX)
		return false;
	if(strchr(out + 1, '/'))
		return false;
	return true;
}

static uint32_t slot_stride_for(uint32_t max_w, uint32_t max_h)
{
	/* Same as shm_slot_stride() in the Python client's protocol.py: 64-byte slot header + max-size BGR24 image, aligned to 4096 */
	uint64_t raw = (uint64_t)RPB_SHM_SLOT_HEADER_SIZE + (uint64_t)max_w * max_h * 3;
	return (uint32_t)((raw + 4095) / 4096 * 4096);
}

bool shm_ring_create(ShmRing *r, const char *name, uint32_t max_w, uint32_t max_h, uint32_t slots, const char *source)
{
	memset(r, 0, sizeof(*r));
	if(!shm_ring_normalize_name(name, r->name, sizeof(r->name)))
	{
		LOGE("shm", "Invalid shared memory name \"%s\" (at most %d characters, no slashes)", name, SHM_NAME_MAX - 1);
		return false;
	}
	if(slots < 2 || max_w == 0 || max_h == 0 || (max_w & 1) || (max_h & 1))
	{
		LOGE("shm", "Invalid frame ring parameters");
		return false;
	}
	r->slot_count = slots;
	r->slot_stride = slot_stride_for(max_w, max_h);
	r->max_w = max_w;
	r->max_h = max_h;
	r->size = (size_t)RPB_SHM_HEADER_SIZE + (size_t)slots * r->slot_stride;

	/* If a frame ring with the same name still has a live writer (alive flag, heartbeat < 1 s, process exists), do not take it over */
	int old = shm_open(r->name, O_RDONLY, 0);
	if(old >= 0)
	{
		/* Names are shared machine-wide: do not read or take over a same-named region created by another user */
		struct stat ost;
		if(fstat(old, &ost) != 0 || ost.st_uid != getuid() || (size_t)ost.st_size < RPB_SHM_HEADER_SIZE)
		{
			close(old);
			LOGE("shm", "%s exists but is not ours (other owner or too small); choose another name with --shm", r->name);
			return false;
		}
		void *hp = mmap(NULL, RPB_SHM_HEADER_SIZE, PROT_READ, MAP_SHARED, old, 0);
		close(old);
		if(hp != MAP_FAILED)
		{
			const rpb_shm_header_t *h = hp;
			uint32_t pid = h->writer_pid;
			uint64_t hb = __atomic_load_n((const uint64_t *)(const void *)((const uint8_t *)hp + OFF_HEARTBEAT), __ATOMIC_ACQUIRE);
			uint32_t flags = __atomic_load_n((const uint32_t *)(const void *)((const uint8_t *)hp + OFF_FLAGS), __ATOMIC_ACQUIRE);
			bool live = h->magic == RPB_SHM_MAGIC && (flags & RPB_SHM_FLAG_WRITER_ALIVE) && pid != 0
				&& (pid_t)pid != getpid() && kill((pid_t)pid, 0) == 0 && mono_ns() - hb < NS_PER_S;
			munmap(hp, RPB_SHM_HEADER_SIZE);
			if(live)
			{
				LOGE("shm", "%s is in use by another writer (pid %u); stop it first or choose another name with --shm", r->name, pid);
				return false;
			}
		}
	}
	/* macOS shm cannot be resized after creation, so remove leftovers first (the Python writer does the same) */
	shm_unlink(r->name);
	int fd = shm_open(r->name, O_RDWR | O_CREAT | O_EXCL, 0600);
	if(fd < 0)
	{
		LOGE("shm", "shm_open(%s) failed: %s", r->name, strerror(errno));
		return false;
	}
	if(ftruncate(fd, (off_t)r->size) != 0)
	{
		LOGE("shm", "ftruncate(%zu) failed: %s", r->size, strerror(errno));
		close(fd);
		shm_unlink(r->name);
		return false;
	}
	void *p = mmap(NULL, r->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if(p == MAP_FAILED)
	{
		LOGE("shm", "mmap failed: %s", strerror(errno));
		shm_unlink(r->name);
		return false;
	}
	r->base = p;

	rpb_shm_header_t hdr;
	memset(&hdr, 0, sizeof(hdr));
	hdr.magic = RPB_SHM_MAGIC;
	hdr.version = RPB_PROTOCOL_VERSION;
	hdr.header_size = RPB_SHM_HEADER_SIZE;
	hdr.slot_count = slots;
	hdr.slot_stride = r->slot_stride;
	hdr.max_width = max_w;
	hdr.max_height = max_h;
	hdr.writer_pid = (uint32_t)getpid();
	hdr.flags = RPB_SHM_FLAG_WRITER_ALIVE;
	hdr.latest_seq = 0;
	hdr.writer_heartbeat_ns = mono_ns();
	snprintf(hdr.source, sizeof(hdr.source), "%s", source ? source : "");
	memcpy(r->base, &hdr, sizeof(hdr));
	/* all slots: seq = 0 */
	for(uint32_t i = 0; i < slots; i++)
		memset(r->base + RPB_SHM_HEADER_SIZE + (size_t)i * r->slot_stride, 0, RPB_SHM_SLOT_HEADER_SIZE);
	__atomic_thread_fence(__ATOMIC_RELEASE);

	LOGI("shm", "Shared memory %s: %u slots x %u bytes (max %ux%u), %.1f MB total",
			r->name, slots, r->slot_stride, max_w, max_h, r->size / 1048576.0);
	return true;
}

uint8_t *shm_ring_begin(ShmRing *r, size_t *capacity)
{
	uint64_t n = r->seq + 1;
	uint8_t *slot = r->base + RPB_SHM_HEADER_SIZE + (size_t)(n % r->slot_count) * r->slot_stride;
	/* Mark write in progress; the release fence ensures seq = 0 is visible before the subsequent data writes */
	__atomic_store_n(u64_at(slot, 0), 0, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	r->cur_slot = slot;
	r->cur_n = n;
	if(capacity)
		*capacity = r->slot_stride - RPB_SHM_SLOT_HEADER_SIZE;
	return slot + RPB_SHM_SLOT_HEADER_SIZE;
}

void shm_ring_commit(ShmRing *r, uint32_t width, uint32_t height, uint32_t format, uint32_t stride_y,
		uint32_t stride_uv, uint32_t data_size, uint64_t t_capture_ns, uint64_t t_source_ns,
		uint32_t frame_index, uint32_t flags)
{
	uint8_t *slot = r->cur_slot;
	if(!slot)
		return;
	rpb_slot_header_t sh;
	memset(&sh, 0, sizeof(sh));
	sh.seq = 0;
	sh.t_capture_ns = t_capture_ns;
	sh.t_source_ns = t_source_ns;
	sh.width = width;
	sh.height = height;
	sh.format = format;
	sh.stride_y = stride_y;
	sh.stride_uv = stride_uv;
	sh.data_size = data_size;
	sh.frame_index = frame_index;
	sh.flags = flags;
	/* fields other than seq (seq stays 0) */
	memcpy(slot + 8, (const uint8_t *)&sh + 8, sizeof(sh) - 8);

	uint64_t n = r->cur_n;
	/* release: publish the sequence number only after data and fields are all written */
	__atomic_store_n(u64_at(slot, 0), n, __ATOMIC_RELEASE);
	__atomic_store_n(u64_at(r->base, OFF_LATEST_SEQ), n, __ATOMIC_RELEASE);
	__atomic_store_n(u64_at(r->base, OFF_HEARTBEAT), mono_ns(), __ATOMIC_RELEASE);
	r->seq = n;
	r->cur_slot = NULL;
}

void shm_ring_abort(ShmRing *r)
{
	r->cur_slot = NULL;
}

void shm_ring_heartbeat(ShmRing *r)
{
	if(r && r->base)
		__atomic_store_n(u64_at(r->base, OFF_HEARTBEAT), mono_ns(), __ATOMIC_RELEASE);
}

void shm_ring_close(ShmRing *r, bool unlink)
{
	if(!r->base)
		return;
	__atomic_store_n(u32_at(r->base, OFF_FLAGS), 0, __ATOMIC_RELEASE);
	munmap(r->base, r->size);
	r->base = NULL;
	if(unlink)
		shm_unlink(r->name);
}
