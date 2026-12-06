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
2. **USB Audio 360 (`TimeoutTim` + улучшения Multi-Hub)** —
   - **Вывод звука 48 кГц (`UAC1` / `UAC2`) + сведение 5.1 -> Stereo:** Захватывает все 6 каналов `XAudioRenderCapture` и автоматически подмешивает центральный и тыловые каналы (`0.7071x` по ITU-R BS.775) в стерео на чистой integer soft-float математике, чтобы в играх с 5.1-миксом (например, *Assassin's Creed 1*) никогда не пропадали шаги и диалоги.
   - **Микрофон 16 кГц и аппаратный микшер Feature Unit:** Поддерживает микрофоны как с 1 каналом (`96 B/ms`, GameSir G7 Pro), так и с 2 каналами (`192/200 B` с допуском OHCI `0xc0050003` на HyperX Cloud II), автоматически снимает Mute и задаёт безопасный уровень громкости на узлах воспроизведения (`0.0 dB` при перегрузе `GET_MAX > +1 dB`) и записи (`FU 10` / `FU 2`).
   - **Авто-подхват при холодном старте (`RGH` и `ABadAvatar` / `XeUnshackle MAX`):** Трёхуровневый перезапуск неподхваченных USB OHCI-портов после стабилизации дашборда (с защитой флешки `Mass0:` и контроллеров `045E:*`).
   - **Нативный UI в Xbox 360 Guide (с защитой `StorageGate` от подвисаний):** Строка `USB Audio` на вкладке «Мультимедиа», встроенный ползунок громкости поверх игр, галочка **`Mono output`** (моно-режим для одного наушника), тест микрофона и отложенная запись `usb_audio360.ini` вне переходов сцен Guide (исправляет редкие подвисания Guide на медленных USB-флешках).
3. **Xbox Wireless Adapter Native (`Jacckii`)** — Нативный драйвер официального USB-адаптера Microsoft (`0x045E:0x02FE` / `0x02E6`) для подключения до 4 геймпадов Xbox One / Series X|S. Ищет файлы прошивки `.bin` прямо рядом с `USB_MULTI_HUB_X360.xex`, в папке `firmware\` и в `Apps\xadapter\`. Если адаптер или файлы `.bin` отсутствуют, модуль работает тихо и не мешает работе `UsbdSecPatch` и `USB Audio`.
4. **Единый диспетчер хуков (`UnifiedHooks`) и координатор (`HubCoordinator`)** — Общий пул трамплинов (32 слота), безопасная цепочка при совпадении адресов, блокировка одновременного сброса USB-портов при старте (`HubBootUsbLock`) и синхронизированный вызов привязок/уведомлений XAM.

---

## Установка и безопасная проверка

> **Целевая версия дашборда:** Xbox 360 **17559** (retail). Проверено на RGH и **Xbox 360 E (`Winchester`, `ABadAvatar` + `XeUnshackle MAX` + `Aurora`)**.

### Шаг 1 — Запуск с USB-флешки (с HDD/SSD или без внутреннего диска)
1. Скопируйте `USB_MULTI_HUB_X360.xex` в корень флешки **FAT32** (`Usb:\USB_MULTI_HUB_X360.xex` / `Usb0:\USB_MULTI_HUB_X360.xex`).
2. В `Hdd:\launch.ini` (или `Usb:\launch.ini`, если консоль запускается только с флешки без HDD/SSD) пропишите плагин, убрав или закомментировав старые `UsbdSecPatch.xex`, `usb_audio360.xex`, `xa.xex`:
   ```ini
   [Plugins]
   plugin1 = Usb:\USB_MULTI_HUB_X360.xex
   ```
   *(В `0.2.0` при старте только с флешки без HDD/SSD плагин не обращается к диску при загрузке и откладывает любое чтение/запись `.ini` и лога и сброс неподхваченных USB-портов до завершения перехода в Aurora и закрытия меню Xbox Guide / USB Audio, работая по прямому пути без создания символической ссылки и без удержания открытых файловых дескрипторов.)*
3. **Совет безопасности:** если после изменения плагина возникнут проблемы с загрузкой, выключите консоль и зажмите **`RB`** на геймпаде во время включения — DashLaunch пропустит загрузку всех плагинов.

### Шаг 2 — Постоянная установка на `Hdd:\`
После успешной проверки с USB перенесите файл на внутренний диск:
```ini
[Plugins]
plugin1 = Hdd:\Plugins\USB_MULTI_HUB_X360.xex
```

### Необязательный конфиг `usb_multi_hub.ini`
Файл конфигурации **не требуется** — по умолчанию включены все модули и сведение 5.1 -> Stereo (`= 1`). Положите [`config/usb_multi_hub.ini`](config/usb_multi_hub.ini) рядом с `USB_MULTI_HUB_X360.xex`, чтобы отключить отдельный модуль или задать приоритет аудиоустройства (например, чтобы внешняя USB-гарнитура работала при подключённом донгле геймпада):
```ini
[Modules]
EnableUsbdSecPatch=1
EnableUsbAudio=1
EnableXboxWirelessAdapter=1

[Audio]
EnableStereoDownmix=1
IgnoreGamepadUsbAudio=0
#PreferredAudioVidPid=03f0:0b92
#IgnoredAudioVidPid=3537:105f
```

### Необязательно: прошивка для Microsoft Xbox Wireless Adapter
Если вы подключаете оригинальный донгл **Microsoft Xbox Wireless Adapter** для геймпадов Xbox One / Series X|S:
1. Запустите `scripts\get-firmware.cmd` на Windows ПК (скрипт скачает официальные пакеты Microsoft Update и проверит SHA-256).
2. Скопируйте `xone_dongle_02fe.bin` и `xone_dongle_02e6.bin` рядом с `USB_MULTI_HUB_X360.xex` (на `Usb0:\` или `Hdd:\`, либо в папку `Apps\xadapter\`).

---

## Проверенные геймпады и беспроводное аудио (`Tested Controllers & Wireless Audio Hardware`)

Проверено на консолях RGH и **Xbox 360 E (`Winchester`, 17559, `ABadAvatar` + `XeUnshackle MAX` + `Aurora`)**:

- **GameSir G7 Pro (`3537:105F` ZZZ / `3537:10A9` Wuchang)** (беспроводной донгл + гарнитура через разъём 3.5 мм): авто-подхват при холодном старте, горячее переподключение, аппаратный микшер + инициализация микрофона (`FU 10`), вывод игрового звука 48 кГц и работа микрофона совместно с XInput-вводом на Xbox 360. *(Примечание: требуется режим Xbox 360 для донгла, доступен бесплатно в **Firmshift**; демонстрация на реальной консоли на [`@Karlliyon1`](https://youtu.be/x3IJyrn82KI).)*
- **HyperX Cloud II (`03F0:0B92`)**: чистый уровень `0.0 dB` (`0x0000`) без хрипа/клиппинга, захват микрофона (`192/200 B` с поддержкой OHCI `0xc0050003` + `FU 2`), микшер в Guide поверх игр.
- **Официальный беспроводной адаптер Microsoft Xbox Wireless Adapter (`045E:02FE` / `045E:02E6`)** + до 4 геймпадов Xbox One / Series X|S.

---

## Сборка и благодарности

Собирается полностью открытым инструментарием **OpenXeChain** + **SynthXEX** (`./build.sh`) под лицензией **GPL-3.0** ([LICENSE](LICENSE)). Полный список авторов и благодарностей (включая **Aleksey / BETEPAH**) приведён в [CREDITS.md](CREDITS.md).
