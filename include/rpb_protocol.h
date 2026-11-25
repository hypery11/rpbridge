// rpbridge 本機協定（C 端）。必須與 Python 端（rpbridge_client/protocol.py，即 opgta6/protocol.py）保持一致。
// 所有整數皆為 little-endian；所有時間戳記皆為 CLOCK_UPTIME_RAW 奈秒
// （clock_gettime_nsec_np(CLOCK_UPTIME_RAW)，等同 macOS 上 Python 的 time.monotonic_ns()）。
#pragma once
#include <stdint.h>

#define RPB_PROTOCOL_VERSION 1

/* ---------------- 共享記憶體影格環（bridge/sim 寫入 → Python 讀取） ---------------- */
#define RPB_SHM_DEFAULT_NAME "/rpb_frames" /* Python 端名稱為 "rpb_frames"（不含斜線） */
#define RPB_SHM_MAGIC 0x46425052u          /* "RPBF" */
#define RPB_SHM_HEADER_SIZE 128
#define RPB_SHM_SLOT_HEADER_SIZE 64
#define RPB_SHM_DEFAULT_SLOTS 4
#define RPB_SHM_DEFAULT_MAX_W 1920
#define RPB_SHM_DEFAULT_MAX_H 1080
#define RPB_SHM_FLAG_WRITER_ALIVE 1u

enum { RPB_FMT_NV12 = 1, RPB_FMT_BGR24 = 2 };

/* 槽標頭 flags */
#define RPB_SLOT_FLAG_DUPLICATE 1u /* 內容與上一張相同（30 fps 遊戲以 60 fps 串流時的重複影格） */

typedef struct __attribute__((packed)) {
	uint32_t magic;               /* RPB_SHM_MAGIC */
	uint16_t version;             /* RPB_PROTOCOL_VERSION */
	uint16_t header_size;         /* 128 */
	uint32_t slot_count;          /* 預設 4 */
	uint32_t slot_stride;         /* 槽與槽的間距（含 64 bytes 槽標頭），4096 的倍數 */
	uint32_t max_width;
	uint32_t max_height;
	uint32_t writer_pid;
	uint32_t flags;               /* bit0 = writer 存活 */
	uint64_t latest_seq;          /* 最近一張「寫完」的影格序號；0 = 尚無影格（offset 32） */
	uint64_t writer_heartbeat_ns; /* writer 至少每 100 ms 更新一次（offset 40） */
	char source[16];              /* "remoteplay"、"sim"…，NUL 結尾 */
	uint8_t reserved[64];
} rpb_shm_header_t; /* 128 bytes */

/* 槽 i 的起點 = RPB_SHM_HEADER_SIZE + i * slot_stride；影像資料從槽起點 + 64 開始。
 * NV12：Y 平面 stride_y*height bytes，緊接著 UV 平面 stride_uv*(height/2) bytes。
 * v1 規定緊密排列：stride_y == stride_uv == width（BGR24 時 stride_y == width*3）。 */
typedef struct __attribute__((packed)) {
	uint64_t seq;          /* 寫入中為 0，資料寫完後最後才設定（release） */
	uint64_t t_capture_ns; /* 影格可用（解碼完成）的時間 */
	uint64_t t_source_ns;  /* 畫面內容首次出現的時間（rpbridge：重複影格沿用前一張；模擬器：遊戲渲染時刻；未知則 0） */
	uint32_t width;
	uint32_t height;
	uint32_t format;       /* RPB_FMT_* */
	uint32_t stride_y;
	uint32_t stride_uv;
	uint32_t data_size;
	uint32_t frame_index;  /* 串流影格計數 */
	uint32_t flags;
	uint8_t reserved[8];
} rpb_slot_header_t; /* 64 bytes */

/* 寫入流程（seqlock）：
 *   n = latest_seq + 1; slot = n % slot_count;
 *   slot.seq = 0 → 寫入資料與欄位 → release barrier → slot.seq = n → header.latest_seq = n
 * 讀取流程：L = latest_seq; slot = L % slot_count; 讀 slot.seq 必須 == L；複製資料；
 *   再讀 slot.seq 仍須 == L，否則重試。 */

/* ---------------- UDP：指令（Python → bridge/sim） ---------------- */
#define RPB_CMD_PORT 47001
#define RPB_TELEM_PORT 47002
#define RPB_CMD_MAGIC 0x43425052u   /* "RPBC" */
#define RPB_TELEM_MAGIC 0x54425052u /* "RPBT" */

enum {
	RPB_CMD_AUTOPILOT = 1u << 0, /* 本封包的搖桿/扳機值要輸出到 PS5 */
	RPB_CMD_ESTOP = 1u << 1,     /* 緊急停止：不輸出自動駕駛值，只放行人類輸入（無人類則中立） */
};

typedef struct __attribute__((packed)) {
	uint32_t magic;     /* RPB_CMD_MAGIC */
	uint16_t version;
	uint16_t flags;     /* RPB_CMD_* */
	uint32_t seq;
	uint64_t t_send_ns;
	uint32_t buttons;   /* ChiakiControllerButton 位元遮罩（bridge 會套用白名單） */
	int16_t lx, ly, rx, ry; /* -32768..32767；x 負=左，y 負=上（同 SDL/chiaki） */
	uint8_t l2, r2;     /* 0..255 */
	uint16_t reserved;
} rpb_cmd_t; /* 36 bytes */

/* ---------------- UDP：遙測（bridge/sim → Python，約 100 Hz） ---------------- */
enum {
	RPB_TEL_SESSION = 1u << 0,   /* Remote Play session 已連線（sim 也設定） */
	RPB_TEL_GAMEPAD = 1u << 1,   /* 有實體手把接在 Mac 上 */
	RPB_TEL_OVERRIDE = 1u << 2,  /* 人類接管中（含 500 ms 保持） */
	RPB_TEL_WATCHDOG = 1u << 3,  /* 自動駕駛指令逾時（>100 ms）→ 改輸出人類/中立 */
	RPB_TEL_AP_OUTPUT = 1u << 4, /* 目前送到 PS5 的是自動駕駛指令 */
	RPB_TEL_ESTOP = 1u << 5,     /* 收到 ESTOP */
	RPB_TEL_GAS_OVERRIDE = 1u << 6, /* 人類只踩油門、疊加在自動駕駛的指令上（不算接管） */
};

typedef struct __attribute__((packed)) {
	uint32_t buttons;
	int16_t lx, ly, rx, ry;
	uint8_t l2, r2;
	uint16_t reserved;
} rpb_pad_t; /* 16 bytes */

typedef struct __attribute__((packed)) {
	uint32_t magic;           /* RPB_TELEM_MAGIC */
	uint16_t version;
	uint16_t flags;           /* RPB_TEL_* */
	uint32_t seq;
	uint64_t t_ns;
	uint32_t last_cmd_seq;    /* 最後收到的指令序號 */
	uint32_t last_cmd_age_us; /* 0xFFFFFFFF = 從未收到 */
	rpb_pad_t human;          /* 實體手把狀態（無手把則全 0） */
	rpb_pad_t output;         /* 實際送到 PS5 的狀態 */
	uint32_t frames_decoded;
	uint64_t last_frame_t_ns;
	uint16_t video_width, video_height;
	uint16_t decode_fps_x100;
	uint16_t reserved;
} rpb_telem_t; /* 80 bytes */

/* bridge 仲裁規則（每個輸出 tick）：
 *   human_active = 有手把 && (|lx|>8192 || |ly|>16384 || |rx|>8192 || |ry|>8192 || l2>30 || r2>30 || buttons!=0)，
 *                  並在最後一次活動後保持 500 ms
 *   ap_fresh = 最後指令的 AUTOPILOT 旗標為 1 && 指令年齡 <= 100 ms
 *   if (ESTOP)                        → 輸出 human（無手把則中立）
 *   else if (ap_fresh && !human_active) → 輸出指令（buttons &= 白名單；預設白名單 = 0）
 *   else                              → 輸出 human（無手把則中立）
 * 擴充（bridge/src/arbiter.h）：
 *   - 輸出的人類搖桿套徑向死區（--human-deadzone，預設 2600；接管門檻仍看原始值）
 *   - 油門疊加（預設開，--no-merge-gas 關）：ap_fresh 且人類只踩 R2（其他都在門檻內）→ 不算 human_active，
 *     輸出指令但 r2 = max(指令, 人類)、l2 = 0，遙測設 RPB_TEL_GAS_OVERRIDE
 */

#define RPB_WATCHDOG_MS 100
#define RPB_OVERRIDE_HOLD_MS 500
