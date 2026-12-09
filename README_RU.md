# USB Multi-Hub X360 (`USB_MULTI_HUB_X360.xex`)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

**USB Multi-Hub X360 (`v0.3.0`)** объединяет пять известных open-source проектов DashLaunch для Xbox 360 RGH/JTAG/BadUpdate в **один файл System DLL (`.xex`)**, освобождая слоты `plugin1..plugin5` в `launch.ini` и согласовывая патчи ядра, исправление прав XInput, вывод звука USB Audio, проводные контроллеры Xbox One / Series по USB-C и драйвер официального беспроводного адаптера без конфликтов хуков.

## Важные примечания перед установкой

- **Это не Bluetooth (`BT360`):** плагин не добавляет поддержку обычных USB Bluetooth-донглов и не подключает геймпады по Bluetooth. Для беспроводных геймпадов Xbox One / Series нужен официальный адаптер Microsoft Xbox Wireless Adapter for Windows (`045E:02FE` или `045E:02E6`).
- **Это не драйвер для Wi-Fi интернета:** файлы прошивки `mt76` нужны только для связи адаптера Xbox Wireless Adapter с геймпадами и не имеют отношения к подключению консоли к сетям Wi-Fi.
- **Работает только в ОЗУ:** плагин загружается в оперативную память при старте DashLaunch, не изменяет NAND и не может повредить встроенный модуль Wi-Fi. После удаления записи из `launch.ini` и перезагрузки консоль возвращается к исходному поведению.
- **Для консолей с `BadUpdate` / Exploit:** подключайте USB-гарнитуру или ЦАП после того, как загрузится дашборд Aurora, а не во время запуска эксплойта.
- **Ограничения проводного режима `XboxInput` (USB-C):** поддерживаются кнопки, курки, стики, кнопка Guide и виброотдача для до 4 проводных геймпадов (`Xbox One / Elite / Series X|S`, `PowerA Wired 24C6:543A`, `PowerA Spectra Infinity 20D6:4002`). Звук через разъём 3.5 мм на самом геймпаде пока не поддерживается, для звука используйте USB-гарнитуру или USB-ЦАП в USB-порту консоли.

---

## Сравнение слотов DashLaunch `launch.ini`

| Конфигурация | Записи в секции `[Plugins]` | Свободно слотов (из 5) |
| :--- | :--- | :---: |
| **Было (5 отдельных `.xex`)** | `UsbdSecPatch.xex` + `XInputCapsPatch.xex` + `usb_audio360.xex` + `xa.xex` + `XboxInput.xex` | **0 слотов** |
| **Стало (`USB_MULTI_HUB_X360.xex`)** | `plugin1 = Hdd:\USB_MULTI_HUB_X360.xex` | **4 слота** |

---

## Состав и архитектура

1. **UsbdSecPatch (`InvoxiPlayGames`)** — Запускается **первым и синхронно** в `DLL_PROCESS_ATTACH` с полным сбросом кэша PowerPC (`dcbst / sync / icbi / sync / isync`) для `UsbdIsDeviceAuthenticated` и `WgcAddDevice`, чтобы устройства, подключённые до включения консоли, не отклонялись ядром. Автоматически проверяет память при старте: если патч уже применён (например, в `XeUnshackle MAX` или образе `xeBuild`), шаг пропускается без перезаписи RAM и сброса кэша CPU.
2. **XInputCapsPatch (`dispew`, Retail `17559`)** — Патч ядра `17559` с проверкой оригинальных инструкций перед записью, устраняющий проблему с распознаванием контроллеров-инструментов для Rock Band / Guitar Hero и сторонних геймпадов. Отключается через `EnableXInputCapsPatch=0`.
3. **USB Audio 360 (`TimeoutTim` + улучшения Multi-Hub)** —
   - **Вывод звука 48 кГц (`UAC1` / `UAC2`) + сведение 5.1 -> Stereo:** Захватывает все 6 каналов `XAudioRenderCapture` и автоматически подмешивает центральный и тыловые каналы (`0.7071x` по ITU-R BS.775) в стерео на чистой integer soft-float математике.
   - **Микрофон 16 кГц и аппаратный микшер Feature Unit:** Поддерживает микрофоны как с 1 каналом (`96 B/ms`, GameSir G7 Pro), так и с 2 каналами (`192/200 B` с допуском OHCI `0xc0050003` на HyperX Cloud II), автоматически снимает Mute и задаёт безопасный уровень громкости.
   - **Защита холодного старта и `BadUpdate`:** отложенный запуск дожидается завершения перехода в Aurora перед установкой USB-хуков и восстановлением неподхваченных USB-портов.
   - **Нативный UI в Xbox 360 Guide (с защитой `StorageGate`):** хук `XuiSceneCreate` ставится только при `EnableGuideUi=1` и подключённой USB-гарнитуре, не мешая плагинам вроде `GodSticks Tools` / `Nova` при игре только с геймпада.
4. **Xbox Wireless Adapter Native (`Jacckii`)** — Нативный драйвер официального USB-адаптера Microsoft (`0x045E:0x02FE` / `0x02E6`) для подключения до 4 беспроводных геймпадов Xbox One / Series X|S.
5. **XboxInput проводной GIP (`bloxmaster0811`)** — Нативный драйвер кабельного подключения (`0xFF/0x47/0xD0`) до 4 геймпадов Xbox One, Elite, Series X|S и совместимых PowerA с кнопкой Guide, виброотдачей и корректным переподключением без конфликта с беспроводным адаптером.
6. **Единый диспетчер хуков (`UnifiedHooks`), координатор и защита ядра `17559`** — Общий пул трамплинов (32 слота), проверка `XboxKrnlVersion->Build == 17559` (на более старых ядрах вроде `17526` небезопасные модули автоматически пропускаются с записью в лог вместо краша/красного огня).

---

## Установка и безопасная проверка

> **Целевая версия дашборда:** Retail Xbox 360 **17559** (при старте проверяется `XboxKrnlVersion->Build == 17559`; на других ядрах вроде `17526` `17559`-зависимые модули безопасно пропускаются с записью в лог). Проверено на RGH и **Xbox 360 E (`Winchester`, `ABadAvatar` + `XeUnshackle MAX` + `Aurora`)**.

### Шаг 1 — Запуск с USB-флешки (с HDD/SSD или без внутреннего диска)
1. Скопируйте `USB_MULTI_HUB_X360.xex` в корень флешки **FAT32** (`Usb:\USB_MULTI_HUB_X360.xex` / `Usb0:\USB_MULTI_HUB_X360.xex`).
2. В `Hdd:\launch.ini` (или `Usb:\launch.ini`, если консоль запускается только с флешки без HDD/SSD) пропишите плагин, убрав или закомментировав старые `UsbdSecPatch.xex`, `usb_audio360.xex`, `xa.xex`:
   ```ini
   [Plugins]
   plugin1 = Usb:\USB_MULTI_HUB_X360.xex
   ```
   *(В `0.3.0` при старте только с флешки без HDD/SSD плагин не обращается к диску при загрузке и откладывает любое чтение/запись `.ini` и лога и сброс неподхваченных USB-портов до завершения перехода в Aurora и закрытия меню Xbox Guide / USB Audio, работая по прямому пути без создания символической ссылки и без удержания открытых файловых дескрипторов.)*
3. **Совет безопасности:** если после изменения плагина возникнут проблемы с загрузкой, выключите консоль и зажмите **`RB`** на геймпаде во время включения — DashLaunch пропустит загрузку всех плагинов.

### Шаг 2 — Постоянная установка на `Hdd:\`
После успешной проверки с USB перенесите файл на внутренний диск:
```ini
[Plugins]
plugin1 = Hdd:\Plugins\USB_MULTI_HUB_X360.xex
```

### Необязательный конфиг `usb_multi_hub.ini`
Файл конфигурации **не требуется** — по умолчанию включены все пять модулей и сведение 5.1 -> Stereo (`= 1`). Положите [`config/usb_multi_hub.ini`](config/usb_multi_hub.ini) рядом с `USB_MULTI_HUB_X360.xex`, чтобы отключить отдельный модуль или задать приоритет аудиоустройства:
```ini
[Modules]
EnableUsbdSecPatch=1
EnableXInputCapsPatch=1
EnableUsbAudio=1
EnableXboxWirelessAdapter=1
EnableXboxInput=1

[Audio]
EnableGuideUi=1
EnableStereoDownmix=1
IgnoreGamepadUsbAudio=0
#PreferredAudioVidPid=03f0:0b92
#IgnoredAudioVidPid=3537:105f
```

### Совместимость со stealth-серверами (`xbGuard`) и меню (`GodSticks Tools`, `Nova`)
- В `launch.ini` ставьте stealth-сервер раньше `USB_MULTI_HUB_X360.xex` (например: `plugin1 = xbdm.xex`, `plugin2 = xbGuard.xex`, `plugin3 = USB_MULTI_HUB_X360.xex`).
- Если другой плагин меняет вкладки Guide, укажите `EnableGuideUi=0` (или `EnableUsbAudio=0`, если нужен только ввод с геймпадов) в `usb_multi_hub.ini`.

### Необязательно: прошивка для Microsoft Xbox Wireless Adapter
Если вы подключаете оригинальный донгл **Microsoft Xbox Wireless Adapter** для геймпадов Xbox One / Series X|S:
1. Запустите `scripts\get-firmware.cmd` на Windows ПК (скрипт скачает официальные пакеты Microsoft Update и проверит SHA-256).
2. Скопируйте `xone_dongle_02fe.bin` и `xone_dongle_02e6.bin` рядом с `USB_MULTI_HUB_X360.xex` (на `Usb0:\` или `Hdd:\`, либо в папку `Apps\xadapter\`).

---

## Проверенные геймпады и беспроводное аудио (`Tested Controllers & Wireless Audio Hardware`)

Проверено на консолях RGH и **Xbox 360 E (`Winchester`, 17559, `ABadAvatar` + `XeUnshackle MAX` + `Aurora`)**:

- **GameSir G7 Pro (`3537:105F` ZZZ / `3537:10A9` Wuchang)** (беспроводной донгл + гарнитура через разъём 3.5 мм): авто-подхват при холодном старте, горячее переподключение, аппаратный микшер + инициализация микрофона (`FU 10`), вывод игрового звука 48 кГц и работа микрофона совместно с XInput-вводом на Xbox 360. *(Примечание: требуется режим Xbox 360 для донгла, доступен бесплатно в **Firmshift**; демонстрация на реальной консоли на [`@Karlliyon1`](https://youtu.be/x3IJyrn82KI).)*
- **HyperX Cloud II (`03F0:0B92`)**: чистый уровень `0.0 dB` (`0x0000`) без хрипа/клиппинга, захват микрофона (`192/200 B` с поддержкой OHCI `0xc0050003` + `FU 2`), микшер в Guide поверх игр.
- **Официальный беспроводной адаптер Microsoft Xbox Wireless Adapter (`045E:02FE` / `045E:02E6`)** + до 4 беспроводных геймпадов Xbox One / Series X|S.
- **Проводные Xbox One / Elite / Series X|S USB-C (`045E:02D1/02DD/02E3/02EA/0B00/0B12`)**, **PowerA Wired (`24C6:543A`)** и **PowerA Spectra Infinity (`20D6:4002`)** через встроенный модуль `XboxInput`.

---

## Сборка и благодарности

Собирается полностью открытым инструментарием **OpenXeChain** + **SynthXEX** (`./build.sh`) под лицензией **GPL-3.0** ([LICENSE](LICENSE)). Полный список авторов и благодарностей (включая **Aleksey / BETEPAH**) приведён в [CREDITS.md](CREDITS.md).
