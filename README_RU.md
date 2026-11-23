# USB Multi-Hub X360 (`USB_MULTI_HUB_X360.xex`)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

**USB Multi-Hub X360** объединяет три известных open-source плагина DashLaunch для Xbox 360 RGH/JTAG в **один файл System DLL (`.xex`)**, освобождая **2 из 5** слотов `plugin1..plugin5` в `launch.ini` и согласовывая патчи ядра, вывод звука USB Audio и драйвер беспроводного адаптера Xbox One / Series без конфликтов хуков.

---

## Сравнение слотов DashLaunch `launch.ini`

| Конфигурация | Записи в секции `[Plugins]` | Свободно слотов (из 5) |
| :--- | :--- | :---: |
| **Было (3 отдельных `.xex`)** | `plugin1 = Hdd:\UsbdSecPatch.xex`<br>`plugin2 = Hdd:\usb_audio360.xex`<br>`plugin3 = Hdd:\xa.xex` | **2 слота** |
| **Стало (`USB_MULTI_HUB_X360.xex`)** | `plugin1 = Hdd:\USB_MULTI_HUB_X360.xex` | **4 слота** |

---

## Состав и архитектура

1. **UsbdSecPatch (`InvoxiPlayGames`)** — Запускается **первым и синхронно** в `DLL_PROCESS_ATTACH` с полным сбросом кэша PowerPC (`dcbst / sync / icbi / sync / isync`) для `UsbdIsDeviceAuthenticated` и `WgcAddDevice`, чтобы устройства, подключённые до включения консоли, не отклонялись ядром. Автоматически проверяет память при старте: если патч уже применён (например, в `XeUnshackle MAX` или образе `xeBuild`), шаг пропускается без перезаписи RAM и сброса кэша CPU.
2. **USB Audio 360 (`TimeoutTim`)** — Вывод игрового звука 48 кГц через USB Audio Class 1/2 (`UAC1` / `UAC2`), микрофон 16 кГц для голосового чата, микшер громкости прямо в **Xbox 360 Guide**, сохранение уровней в `usb_audio360.ini`.
3. **Xbox Wireless Adapter Native (`Jacckii`)** — Нативный драйвер официального USB-адаптера Microsoft (`0x045E:0x02FE` / `0x02E6`) для подключения до 4 геймпадов Xbox One / Series X|S. Ищет файлы прошивки `.bin` прямо рядом с `USB_MULTI_HUB_X360.xex`, в папке `firmware\` и в `Apps\xadapter\`. Если адаптер или файлы `.bin` отсутствуют, модуль работает тихо и не мешает работе `UsbdSecPatch` и `USB Audio`.
4. **Единый диспетчер хуков (`UnifiedHooks`) и координатор (`HubCoordinator`)** — Общий пул трамплинов (32 слота), безопасная цепочка при совпадении адресов, блокировка одновременного сброса USB-портов при старте (`HubBootUsbLock`) и синхронизированный вызов привязок/уведомлений XAM.

---

## Установка и безопасная проверка

> **Целевая версия дашборда:** Xbox 360 **17559** (retail).

### Шаг 1 — Безопасный тест с USB-флешки (`Usb0:\`)
1. Скопируйте `USB_MULTI_HUB_X360.xex` в корень флешки **FAT32** (`Usb0:\USB_MULTI_HUB_X360.xex`).
2. В `Hdd:\launch.ini` временно пропишите плагин с флешки (убрав или закомментировав старые `UsbdSecPatch.xex`, `usb_audio360.xex`, `xa.xex`):
   ```ini
   [Plugins]
   plugin1 = Usb0:\USB_MULTI_HUB_X360.xex
   ```
3. **Совет безопасности:** если после изменения плагина возникнут проблемы с загрузкой, выключите консоль и зажмите **`RB`** на геймпаде во время включения — DashLaunch пропустит загрузку всех плагинов.

### Шаг 2 — Постоянная установка на `Hdd:\`
После успешной проверки с USB перенесите файл на внутренний диск:
```ini
[Plugins]
plugin1 = Hdd:\Plugins\USB_MULTI_HUB_X360.xex
```

### Необязательный конфиг `usb_multi_hub.ini`
Файл конфигурации **не требуется** — по умолчанию включены все 3 модуля (`= 1`). Если нужно отключить один из модулей для диагностики, положите [`config/usb_multi_hub.ini`](config/usb_multi_hub.ini) рядом с `USB_MULTI_HUB_X360.xex`.

### Необязательно: прошивка для Microsoft Xbox Wireless Adapter
Если вы подключаете оригинальный донгл **Microsoft Xbox Wireless Adapter** для геймпадов Xbox One / Series X|S:
1. Запустите `scripts\get-firmware.cmd` на Windows ПК (скрипт скачает официальные пакеты Microsoft Update и проверит SHA-256).
2. Скопируйте `xone_dongle_02fe.bin` и `xone_dongle_02e6.bin` рядом с `USB_MULTI_HUB_X360.xex` (на `Usb0:\` или `Hdd:\`, либо в папку `Apps\xadapter\`).

---

## Проверенные геймпады и беспроводное аудио (`Tested Controllers & Wireless Audio Hardware`)

- **GameSir G7 Pro** (беспроводной донгл + гарнитура через разъём 3.5 мм): вывод игрового звука 48 кГц и работа микрофона через встроенный в контроллер аудиоканал совместно с XInput-вводом на Xbox 360.
- Официальный беспроводной адаптер Microsoft Xbox Wireless Adapter (`045E:02FE` / `045E:02E6`) + до 4 геймпадов Xbox One / Series X|S.

Поддержать проект и дальнейшее тестирование на реальных консолях RGH: **https://ko-fi.com/hokiet**

---

## Сборка и благодарности

Собирается полностью открытым инструментарием **OpenXeChain** + **SynthXEX** (`./build.sh`) под лицензией **GPL-3.0** ([LICENSE](LICENSE)). Полный список авторов и благодарностей (включая **Aleksey / BETEPAH**) приведён в [CREDITS.md](CREDITS.md).
