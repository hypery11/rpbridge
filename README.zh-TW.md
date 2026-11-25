# rpbridge

**macOS 上的無頭 PS5 遙控遊玩（Remote Play）用戶端，附一個很小的本機 API。**
你的程式從共享記憶體讀主機畫面，用 UDP 送手把輸入。不需要擷取卡、不需要轉接器。

- 畫面：VideoToolbox 硬體解碼的 NV12，最高 1080p60，無鎖影格環；每張都有時間戳記，可以量真正的延遲。
- 手把：`127.0.0.1` 上 36 bytes 的指令，100 Hz 遙測回傳，任何語言都能用。
- 人永遠優先：一碰自己的手把就立刻交回給你；程式停止送指令，100 ms 內主機收到中立；沒允許就不能按按鈕。
- 不用主機也能測：`rpbridge selftest`、`rpbridge decodetest`。

以 [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) 的 libchiaki（v1.10.1，釘選）為基礎，用主機自己的配對流程，只在區域網路內。

```bash
git clone https://github.com/hypery11/rpbridge.git && cd rpbridge
scripts/build.sh
python3 -m venv .venv && .venv/bin/pip install -e "python[view]"
.venv/bin/python tests/test_selftest_interop.py      # 不需要主機
build/rpbridge discover
build/rpbridge register --host 192.0.2.10 --psn-account-id 'AbCdEfGhIjk=' --pin 12345678   # PS5：設定 → 系統 → 遙控遊玩 → 連結裝置
build/rpbridge run --wake
.venv/bin/python examples/watch.py
```

協定見 [PROTOCOL.md](PROTOCOL.md)（英文）。用 rpbridge 做的專案：[openpilot-gta6](https://github.com/hypery11/openpilot-gta6)（openpilot 在原廠 PS5 上開單機開放世界遊戲）。

只支援單機、離線用途。授權：rpbridge 為 AGPL-3.0-only 加 OpenSSL 例外；協定、Python 用戶端與範例為 MIT。
本專案與 Sony 及任何遊戲發行商無關。
