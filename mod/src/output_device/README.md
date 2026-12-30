# Output device selector

## 功能

- 在 Apple Music 的 `VolumeButton` 左側加一個「輸出裝置」按鈕，flyout 內容為：
  - `Default`：跟隨 Windows 預設裝置（共享模式）
  - 每個 active render endpoint（共享模式）
  - `[Exclusive] <裝置>`：指定裝置並開啟獨占模式
- 切換裝置或獨占模式都在 Apple Music 重建輸出時生效：換到不同格式的歌曲、手動換歌、拖曳進度條，或暫停約 5 秒後恢復播放。同格式的歌曲連續播放時沿用原本的輸出。
  - 生效前，目前歌曲維持原本的輸出；關閉獨占模式也會繼續獨占播放，不會中斷聲音。
  - 選單標示目前獨占的裝置（使用中），以及已選定但尚未生效的裝置（下一首生效）。
  - 切到共享模式時，若裝置不支援 Apple 沿用的格式，由 Windows 轉換格式。
- 裝置不存在時，共享模式改用 Windows 預設裝置；獨占模式回報錯誤，不佔用其他裝置。
- 歌曲結束且沒有接續播放時，狀態回到等待播放。
- 未播放時設定輸出位深覆寫，會以選定的裝置檢查格式是否支援。
- 獨占模式開關不會跨 broker 重啟保存，每次啟動都是關閉狀態。

## 實作

| 檔案 | 所在 process | 內容 |
|---|---|---|
| `OutputDeviceUi.cpp` | `AppleMusic.exe`（`am-exclusive-ui.dll`） | 每 1.5 秒檢查 `MainWindow` / `MiniPlayerWindow`，按鈕不在就重新插入；以 `Role::Controller` 連線 broker，送出 `SetEnabled`，並讀取 status 來顯示勾選狀態 |
| `EndpointRedirect.cpp` | `AMPLibraryAgent.exe`（`am-exclusive-hook.dll`） | 替換 `IMMDeviceEnumerator` vtable 的 `GetDefaultAudioEndpoint` slot，把 Apple 取得的預設 render endpoint 換成選定裝置 |
| `EndpointRedirect.h` | `AMPLibraryAgent.exe` | 提供選定裝置的資訊給 `HookDll.cpp`；`OpenReplacementDevice` 在 `IMMDevice::Activate` 把 Apple 快取的裝置換成目前選定的裝置；`ObserveSharedClient` 記錄共享輸出實際開啟的裝置，並在格式不受支援時啟用 Windows 格式轉換 |
| `SelectedEndpoint.h` | 兩者與 broker 共用 | 透過 `Local\AMExclusive.OutputDevice.SelectedEndpoint.<SID>` named shared memory 傳遞選定的 endpoint ID，以及共享輸出實際開啟的 endpoint ID |
| `OutputDeviceLog.h` | 兩者共用 | 寫入 DLL 旁的 `am-exclusive-output-device-ui.log` / `am-exclusive-output-device-hook.log` |
| `CMakeLists.txt` | — | 把上述 source 加進 `am_exclusive_ui` / `am_exclusive_hook`，並為 UI link `uuid` |

兩個 DLL 都在 static initializer 中建立 thread 啟動。

## 修改的既有檔案

- `mod/CMakeLists.txt`：結尾 `include` 本目錄的 `CMakeLists.txt`
- `mod/src/Broker.cpp`：`wmain` 初始化後，將 `enabledIntent` 設為 `0`、`state` 設為 `Off`；`ProbeOutputOverride` 在未播放時使用選定的裝置，裝置不存在時回報錯誤；關閉獨占時維持 `DisablePending`，直到 Agent 回報 `Off`
- `mod/src/audio_v2/AudioCoreRuntime.*`：獨占 sink 直接開啟選定的裝置；新增 `Released` event
- `mod/src/audio_v2/WasapiExclusiveSink.cpp`：指定的裝置不是 active 時回傳 `ERROR_NOT_FOUND`
- `mod/src/HookDll.cpp`：提供選定的裝置給 runtime、轉送 `Released`、填入 `endpointName`；關閉獨占時等 Apple 停止目前的輸出才套用
- `mod/src/IpcProtocol.h`、`mod/src/UiAdapter.cpp`：`EndpointUnavailable` 的錯誤對應與顯示文字；`UiAdapter.cpp` 在設定頁標示下一首生效
