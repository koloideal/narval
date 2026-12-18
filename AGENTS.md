# Narval — архитектурные правила и инварианты

Narval — runtime для запуска немодифицированных Flipper Zero `.fap` приложений на Android.
Первый практический фокус — игры и UI-oriented приложения. Аппаратно-зависимые NFC/Sub-GHz/IR/GPIO
функции в MVP заглушаются корректными «пустыми» backend'ами, а не удаляются из модели.

Этот файл — основной источник архитектурных решений. Перед изменением runtime, loader'а,
scheduler'а или API-слоя сначала прочитай этот документ. Если решение меняется, обнови файл в том же
изменении.

## 1. Принципиальная модель

Narval — это **HLE runtime приложений**, а не эмулятор полного железа Flipper и не полная эмуляция
прошивки.

Мы исполняем настоящий Cortex-M4/Thumb-2 guest code, но реализуем firmware API высокоуровнево на
host-стороне:

```text
FAP guest code
  -> CPU execution engine
  -> imported firmware API thunk
  -> Narval API boundary
  -> host-side firmware services
```

Полная эмуляция STM32WB55, interrupt/DMA/SPI/radio core и всей прошивки осознанно не является целью
MVP. Такой путь на порядок дороже и не нужен для запуска простых приложений.

## 2. Технологический стек

```text
Android UI:      Kotlin + Jetpack Compose, framebuffer через SurfaceView/Canvas
Runtime core:    C++20
CPU engine:      сначала Unicorn, но строго за интерфейсом CpuEngine
Canvas/text:     реализация поведения u8g2/Flipper canvas; шрифты подключаются отдельно
Build core:      CMake + CTest
Build Android:   Gradle/Kotlin DSL + Android NDK/CMake
Desktop debug:   headless CLI на C++
Tools:           Python только для corpus analysis/generation/regression helpers
Tests:           GoogleTest/CTest + Python integration/corpus runner
```

Rust не используется в первом skeleton, чтобы не добавлять лишний FFI поверх Unicorn/JNI/u8g2.
Если позже будет написан собственный Thumb-2 interpreter, решение можно пересмотреть локально за
интерфейсом `CpuEngine`.

Unicorn интегрируется через CMake FetchContent, pinned tag `v2.1.4`, только ARM backend
(`UNICORN_ARCH=arm`); `NARVAL_WITH_UNICORN` по умолчанию ON, но может быть выключен для чистых
loader/unit builds. Это решение для spike/MVP, не необратимая архитектурная зависимость.

## 3. Архитектурные зоны ответственности

Не должно быть god object вроде `Emulator`, который знает всё. Есть маленький public facade, но он
только координирует use cases и не реализует ELF/API/GUI/CPU сам.

### 3.1 Слои

```text
Adapters
  cli/                 headless CLI, файловый ввод/вывод, PBM/PNG dump
  android/             Compose UI, JNI bridge, Android lifecycle/storage/input
       |
       v
Application facade
  core/application/    install/load/start/stop/input/subscribe use cases
       |
       v
Runtime orchestration
  core/runtime/        RuntimeSession, guest execution scheduler, continuations
       |
       +-------------> core/cpu/       CpuEngine interface, guest CPU context, run slices
       +-------------> core/memory/    guest address space, heap, handles, typed access
       +-------------> core/api/       ABI boundary, resolver, profiles, call marshalling
       +-------------> core/services/  firmware service implementations,
       |                     семантически разделённые по ролям (2025-12-18):
       |                     kernel/ — furi os: furi_service + furi/ (string,
       |                     sync, threads, timers, pubsub, hal, path), libc,
       |                     guest printf. gui/ — рендеринг и тулкит:
       |                     gui_service, canvas, elements, view pipeline,
       |                     u8g2, widgets/ разнесён по типам виджетов
       |                     (dialog, popup, submenu, text_input, file_browser,
       |                     button_menu, number_input, byte_input,
       |                     variable_item_list, misc, widget_core).
       |                     system/ — storage/ (file_ops, streams,
       |                     flipper_format, storage_core), notification,
       |                     plugins, assets. hardware/ — nfc/ (crypto1,
       |                     iso3a, iso4a, mifare_classic, ultralight,
       |                     listener, scanner, device_data, poller_core),
       |                     bt, infrared, subghz, lfrfid, peripheral hal,
       |                     input hardware. Корень services/ — только
       |                     framework: firmware_service, service_registry.
       |                     Сплиты механические depth-aware (column-zero границы
       |                     + баланс скобок): класс один, поведение идентично,
       |                     набор функций сверяется до/после (333/333 gui,
       |                     190/190 furi, 144/144 widgets, 116/116 nfc,
       |                     106/106 storage).
       |
       v
Domain / platform-neutral model
  core/domain/         manifests, symbols, errors, compatibility, value types
       ^
       |
Loader pipeline
  core/loader/         ELF parser, section model, relocation plan, assets reader
```

Правило зависимостей:

- `domain` ни от кого не зависит;
- `loader`, `memory`, `cpu`, `api`, `services` не знают про CLI/Android;
- `runtime` знает интерфейсы портов, но не конкретный Unicorn, Android или host filesystem;
- конкретные реализации портов живут в adapters или `core/*/impl` и подключаются composition root'ом;
- CLI/Android зависят только от application facade и DTO, не копаются внутри CPU/memory.

### 3.2 Основные порты

Интерфейсы являются архитектурными seams. Их нельзя удалять или обходить напрямую без обновления
этого файла.

- `CpuEngine` — выполнение guest instructions, сохранение/восстановление `CpuContext`, hooks.
- `GuestMemory` — map/unmap/protect/read/write/allocate guest memory.
- `ApiResolver` — разрешение import symbols по имени/hash с учётом API profile.
- `ApiInvoker` / ABI boundary — чтение аргументов, вызов host implementation, запись результата.
- `Clock` — виртуальное время, tick conversion, timers.
- `InputSink` — внешние key events.
- `FramebufferSink` — уведомление UI о новом frame.
- `LogSink` — structured runtime logs.
- `VirtualStorageBackend` — backing storage для `/ext` и `/int`.
- `HardwareBackend` — NFC/Sub-GHz/IR/GPIO и другие периферийные сервисы.

## 4. Ключевые runtime-инварианты

### 4.1 Guest memory

1. Все guest pointers — 32-bit little-endian. В коде используется явный тип `GuestPtr`, а не
   `uint32_t` «просто число» и не host pointer.
2. Host pointers никогда не записываются в guest memory.
3. Opaque host objects передаются гостю как стабильные 32-bit handles из `HandleTable`.
4. Структуры, которые guest читает напрямую, должны физически лежать в guest memory с точным
   ARM32 layout, packing, alignment и endianness.
5. Null page не mapped; null dereference должен диагностироваться сразу.
6. `.text` получает Read|Execute; все не-exec loadable секции — Read|Write. На железе весь образ
   fap живёт в RAM и loader НЕ ставит MPU-защиту на `.rodata`: приложения валидно самопатчат
   дескрипторные таблицы в формально-readonly секциях (fmf2usb_midi, midiocarina).
7. `.bss` всегда зануляется.
8. `malloc/calloc/realloc/free` выделяют память только в guest heap.
9. Чтение/запись за границами mapped memory — structured error, не silent corruption.
   Исключения free-политики (firmware memmgr не валидирует — приложения на железе
   «выживают» после небрежных free, а валить весь guest хуже утечки):
   - interior pointer внутри любого блока — толерантный no-op;
   - exact-start освобождённого блока (double-free) — толерантный no-op: find_allocation
     матчит только живые блоки, поэтому exact-start попадание в scan — всегда free-блок;
   - значение в диапазоне когда-либо выданных handles (`HandleTable::was_issued` tombstone
     через cursor) — no-op: module-объекты (submenu/widget/…) в прошивке — heap-структуры,
     а в narval — маленькие integer handles; easy_flipper-паттерн легитимно передаёт их
     в libc free, и удалённый из таблицы handle обязан оставаться распознаваемым.
   Инвариант 4.1.11 прецедент: arg-order внешних API сверяется с прошивкой ДО реализации —
   `furi_thread_alloc_ex` читал entry из r0 (указатель на имя потока) вместо r2 — worker
   стартовал по адресу строки и умирал молча; баги этого класса не падают громко.
10. Эмулятор не обязан воспроизводить точные адреса Flipper RAM. Важны ABI и layout, не физический
    адресный план оригинального MCU.
12. `malloc` возвращает нулевую память — и это измеренное решение, не дефолт. Эксперимент
    2025-12-16: uniform 0xAA fill ради hardware fidelity (на железе heap — переработанная
    SRAM) дал 5 улучшений против 26 регрессий в корпусе (crash 4→19): неинициализированные
    pointer-поля становятся wild pointers (hangman падает на free(0xAAAAAAAA)). Реальный
    hardware garbage — не uniform pattern: pointer-слоты там практически всегда нули или
    валидные stale pointers, поэтому приложения работают. Верная модель мусора неизвестна
    без замеров на железе, а zero fill эмпирически ближе к железу, чем любой uniform fill.
    Контрпример известен и записан: gameoflife ключует посев поля на uninitialized byte
    и на нулевой куче остаётся пустым — это цена решения, пока нет данных о реальном
    распределении heap garbage.
    Дополнение 2025-12-18: обнуление распространено на recycled блоки, не только свежие
    страницы. Исходная реализация зероила память лишь accidental'но (unicorn мапит нули),
    а free-list переработка возвращала грязные байты — blackjack писал строку "Blackjack
    config file" в heap, освобождал блок, и malloc(0x14) ноды анимационной очереди
    подхватывал ASCII-мусор в слот callback'а: приложение читает неинициализированный
    node+8 и прыгает по нему как на функцию (pc=0x6f63206b = "k co"). На железе тот же
    UB выживает потому что stale-слоты там практически всегда нули или валидные указатели;
    строгое обнуление при allocate() — прямое завершение этого инварианта, не смягчение.
**furi_string_free — tombstone, не инвалидация (2025-12-18):** firmware free
освобождает heap-память строки, но struct и контент переживают free до перезаписи —
producer-consumer приложения (sigdiary) передают строки между потоками и читают их
после того, как производитель уже освободил; гонку железо практически всегда выигрывает.
Narval держал строгую инвалидацию handle'а — честнее, но неправдоподобно: чтение
use-after-free паттерна валило guest с "invalid furi string handle". Теперь free
ставит tombstone-флаг, объект остаётся читаемым — reads падают в ту же guest-память,
которая перерабатывается естественно (stale или мусор — точная hardware семантика),
double-free — tolerated no-op по инварианту 4.1.9. Handles монотонны, коллизий нет.

11. Unicorn-backed memory работает page-granular. Поэтому executable/data regions, требующие разных
    permissions, должны выделяться с page-separated starts при использовании этого backend.
    Доступ (read/write/is_mapped) проверяется по **page-aligned границам** региона
    (`RegionRecord::aligned_base`/`aligned_size`), не по byte-exact `size`: Unicorn реально
    замапил всю страницу, и guest-код может валидно читать slack после конца секции — на
    железе fap-образ лежит в одном непрерывном RAM-блоке с хвостом до конца страницы.
    Доказано pet_your_dolphin: bitmap `_I_*_mask` физически начинается в .rodata и уходит
    за его byte-size в хвост страницы.

Условная guest memory map:

```text
0x00000000  null guard, not mapped
0x10000000  loaded sections (.text/.rodata/.data/.bss)
0x20000000  guest heap
0x30000000  guest stacks / execution contexts
0x60000000  imported API thunks/trampolines (executable external-RAM window)
0x70000000  imported API variables / backing structs
```

Карта может меняться, но только централизованно в memory layout module.
Диапазон 0x40000000..0x5fffffff нельзя использовать для executable thunks под Cortex-M/Unicorn:
это peripheral/XN окно ARM memory map, и fetch там завершается CPU exception.

### 4.2 ABI и API boundary

1. Target ABI — ARM EABI little-endian, Thumb-2, Cortex-M4, hard-float:
   `-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16`.
2. Integer/pointer args и возврат следуют AAPCS; hard-float marshalling не упрощаем.
   `CpuContext.pc` хранит canonical even instruction address; bit0 у imported/exported function
   pointers остаётся частью function pointer value и снимается только на CPU execution boundary.
   Unicorn M-class требует Thumb entry start с установленным bit0, но это detail адаптера, а не
   portable contract runtime.
3. Variadic functions (`printf`, `snprintf`, `furi_log_print_format`, wrappers) — отдельная зона
   ответственности. Их нельзя «просто пробросить» в host libc.
4. `%s`, `%p` и подобные форматы должны читать данные из guest memory, а не host memory.
5. Передача/возврат структур по значению реализуется только после явного ABI rule для конкретного
   случая. Зафиксированные правила:
   - Возврат структуры >4 байт по значению: по AAPCS скрытый out-pointer едет в r0 как первый
     аргумент, объявленные параметры сдвигаются на один, r0 на возврате повторяет out-pointer.
     Реализация обязана писать struct layout в guest memory по указателю из arg0, а не класть
     поля в регистры. Прецедент: `dolphin_stats` (DolphinStats, 24 байта) — чтение arg1 как
     дескриптора молча бы сдвинуло весь конвейер.
6. Импорты бывают функциями **и переменными**. Для переменных нужны backing objects в guest memory.
7. Неизвестный import не должен молча становиться no-op. Он либо блокирует load, либо явно stubbed
   и попадает в compatibility report.
8. API version в manifest — диагностический сигнал и вход для profile selection, но не единственный
   критерий запуска. Основной критерий — разрешимость и поведенческая поддержка конкретных imports.
9. `ApiResolver` должен быть profile-aware, даже если изначально поддерживается один профиль.
10. Реализации API не размещаются внутри resolver. Resolver связывает символ и thunk; host behavior
    живёт в services.
11. Порядок аргументов каждой реализации API сверяется с заголовком прошивки, а не с интуицией по
    имени. Подтверждённый системный прецедент: `furi_thread_alloc_ex(name, stack_size, callback,
    context)` читался как `(callback, stack, context)` — каждый worker thread стартовал по адресу
    строки с именем и умирал молча, что дало десятки «замороженных» приложений. Баги этого класса
    не видны в компиляции и не падают громко: сигнатура всегда «четыре u32». Локальный клон
    прошивки живёт в `~/.cache/flipperzero-firmware` — сверка обязательна до реализации, а не после.
12. `view_stack_input` в прошивке опускает событие по стеку сверху вниз, пока кто-то не consumed;
    у самого стека нет pop-on-back логики. Host-backed module views участвуют в propagation
    синхронно, guest views — через continuation в input result meta.
13. Ширина доступа к guest-объектам сверяется с типом в заголовке прошивки, а не с удобным u32.
    Прошивка собрана с `-fshort-enums`: enum-объекты в guest memory — 1 байт, если enum
    вмещается, а не 4. bool — тоже 1 байт. Подтверждённый прецедент: `furi_string_utf8_decode`
    читал `FuriStringUTF8State*` как u32 — wide access подхватывал байты соседнего unicode
    в значение state (машина мгновенно уходила в ERROR) и затирал чужое поле на writeback;
    кадр hangman.fap держит state по невыравненному адресу в байте ниже 4-выровненного u32.
    То же касается полей bool/enum внутри materialized struct: 4-байтовое допущение сдвигает
    все последующие поля (см. 4.4.2 про точные C-layout'ы).

### 4.3.0 CPU hook cost decision (перевернуто 2025-12-18, измерено)

Исходное решение «не трогать» базировалось на неверной атрибуции: считалось,
что налог 2.3x — цена per-instruction hook'а как такового. Свежий
микробенчмарк (thumb tight loop, Cortex-M4, тот же стенд):

- одиночный пользовательский UC_HOOK_CODE, count=0: **93-110M insn/s** — налога нет;
- ДВА per-instruction hook'а: **37-40M insn/s** — вот истинный механизм;
- uc_emu_start count>0 реализован внутри unicorn регистрацией СКРЫТОГО
  второго UC_HOOK_CODE (`hook_count_cb` в uc.c) — вот откуда была пара;
- UC_HOOK_MEM_INVALID событийный и налога не создаёт.

**Текущая архитектура**: ровно ОДИН UC_HOOK_CODE — точный per-instruction
счёт, детекция thunk до исполнения и бюджетный стоп (`uc_emu_stop` внутри
хука при достижении budget_limit). count параметру uc_emu_start ВСЕГДА 0 —
иначе unicorn молча добавляет второй hook и налог 2.4x возвращается.
Backup thunk-детекция: udf в thunk-памяти фолтит UC_ERR_INSN_INVALID с pc
точно на входе thunk — срабатывает, если hook-путь когда-либо сломается.
Запрещено добавлять второй UC_HOOK_CODE/UC_HOOK_INSN без измерения пары.

Дополнительно измеренные стоимости (mode7_demo как io-heavy эталон,
~2800 storage_file_read/слайс):
- capture/restore регистров — batch-вариант (uc_reg_read/write_batch),
  ~100 индивидуальных qemu-переходов на цикл было упаковано в 4;
- остаточная стоимость API dispatch — сам цикл emu stop/start, память
  и service logic — архитектурная цена HLE, не устранена.

Android pump loop: адаптивный сон — sleep(1ms) только при отсутствии работы
(RuntimeSliceResult.work_done: callbacks/threads/main). До этого потолок
был ~1000 pump/сек × 4000 инстр = 4M insn/s для main-context compute —
single-digit fps для software renderer'ов независимо от скорости эмуляции.
Бюджет main-слайса поднят 4000 -> 16000 (задержка инпута <200мкс при
90M insn/s — неощутима).

### 4.3 Scheduler и callbacks

Это центральный инвариант проекта. Его нельзя «временно» заменить блокирующими host threads без
отдельного архитектурного решения.

1. Не создаём host thread на каждый guest `furi_thread` как базовую модель.
2. Базовая модель — green threads/execution contexts внутри runtime.
3. Любой blocking API вызов рассматривается как suspension point:
   - сохранить guest CPU context;
   - сохранить continuation/return pc;
   - пометить execution context blocked;
   - выйти из CPU execution;
   - позже записать return value в guest registers и продолжить.
4. Input callbacks, timer callbacks и thread bodies — отдельные guest execution contexts.
5. Callback в guest вызывается через явный `GuestCall` механизм: установить args/registers/stack,
   направить LR на magic return address, выполнить bounded slice, восстановить/завершить context.
6. Scheduler запускает каждый context ограниченным budget инструкций/времени для кооперативной
   preemption.
7. `furi_delay_*` использует virtual time, а не host sleep.
8. Mutex/semaphore/queue/timer должны быть моделью runtime, а не набором случайных no-op.
9. В MVP callbacks предполагаются короткими и неблокирующимися, но это ограничение должно быть
   явно задокументировано и диагностировано.
10. Nested callbacks/reentrancy должны учитываться в `CpuEngine` contract. Если Unicorn ограничивает
11. Каждая реализация wait-satisfaction обязана сначала проверять `wait.reason` и возвращать
    пустой optional для чужих reason'ов. Отличие «нет ответа» от «ответ 0» критично: возврат
    engaged optional для чужого wait мгновенно будит заблокированный context с ложным результатом.
    Именно так `try_satisfy_file_browser` когда-то будил `view_dispatcher_run`, и dispatcher-based
    приложения завершались за два slice, не успев нарисовать ни кадра.
12. GUI orchestration (pump_redraw, work queue) качается независимо от состояния main context.
    Dispatcher-приложения проводят всю жизнь заблокированными в `view_dispatcher_run` — если
    качать GUI только пока main context runnable, отрисовка никогда не наступит.
13. Firmware-триггеры первичной отрисовки: `gui_add_view_port` завершается `gui_update` — это
    единственный способ первого кадра для direct-viewport приложений, которые никогда не вызывают
    `view_port_update`. Narval воспроизводит это поведение, а не только explicit-update путь.
14. libc-функции с out-параметрами (`strtoul` endptr и т.п.) обязаны писать результат в guest
15. Heatshrink-декодер обязан воспроизводить каноничную семантику окна: backreference индексирует
16. Порядок аргументов guest callbacks обязан совпадать с firmware-сигнатурами точь-в-точь —
    сверять с исходником прошивки, не с интуицией. Инверсия (event, context) вместо (context, event)
    не падает на месте вызова: маленький integer (index/event id) уходит в r0 как «указатель»,
    и краш происходит глубоко внутри guest-кода коллбэка при первом чтении члена структуры.
    Диагностическая сигнатура — memory fault read по крошечному адресу (0x4, 0x8, индекс+offset).
    Обнаружены и исправлены две инверсии: submenu item callback и dispatcher custom event.
    При добавлении новых callback-типов — audit против firmware .h/.c обязателен.
    циркулярное окно 2^window_sz2 байт, изначально заполненное нулями, а не produced output.
    Поток валидно начинается с backref'а — именно так сжимаются sparse bitmaps. Формат icon frame:
    флаг сжатия (1 байт), reserved, u16 LE размер потока, heatshrink window=8 lookahead=4 MSB-first;
    несжатый кадр — флаг 0 и сразу XBM-байты. Валидация — visual на когерентность bitmap'а, unit-test
    векторов недостаточно (короткие вектора не упираются в zero-window семантику).
    memory по guest-указателю, пересчитанному на guest base. Парсеры embedded-данных продвигаются
    именно по endptr; его потеря = чтение нулевого указателя на следующей итерации.
    nested execution, это инкапсулируется там, а не протекает во всю систему.
17. Mutex release обязан резервировать ownership за ожидающим waiter'ом (handoff), а не
    открывать free-for-all. Satisfier видит `!locked` только в момент проверки: context,
    держащий mutex почти всё время и re-acquire'ящий его внутри того же slice, вечно
    побеждает гонку, и callback work item голодает навсегда (подтверждено microcity:
    draw callback висел в furi_mutex_acquire, все view_port_update дропались —
    queue никогда не пустела). Handoff: release при waiters>0 оставляет locked=true
    и ставит handoff=true; satisfier грантит handoff'нутому waiter'у.
18. `GuiService::framebuffer_` — рабочий буфер: prepare-hook draw work item'а чистит его
    до guest-перерисовки, и снапшот в произвольный момент может поймать mid-render
    состояние. Физический экран показывает последний ЗАВЕРШЁННЫЙ кадр — это
    `published_frame_`, обновляемый после каждого успешного merge и после host-draws.
    Читатели (PBM dump, UI sink) идут через accessor, который отдаёт published frame.
    Также: firmware вызывает `canvas_reset()` перед каждым viewport draw — prepare-hook
    обязан сбрасывать `canvas->color=1`/`font=0`, иначе `canvas_set_color(0)` из
    одного draw callback прожигает все последующие кадры (dice_rm: чёрный экран).

19. Private-стеки nested invoke_sync выводятся из ротации при blocking-конверсии. Слот
    `stacks[depth]`, чьи фреймы принадлежат suspended-continuation'у, обязан получить
    свежий буфер ДО возврата из invoke_sync — и индекс слота считается от фактически
    потреблённого depth (после ++depth это depth-1). Ошибка индексации оставляет живые
    фреймы активным слотом: следующий same-depth invoke_sync стартует с того же верха
    стека и затирает всю return-цепочку continuation'а — размотка читает нули,
    сигнатура pc=0/lr=0/sp в heap-области 0x20000xxx с занулённым стеком
    (подтверждено bad_usb на устройстве: краш после выбора скрипта в модальном
    браузере, в CLI не воспроизводился из-за иной чередовости помпов). Смежные
    дисциплины: тред с fault'ом НЕ реинициализируется молча (context_initialized —
    явный флаг, не выводимый из pc==0); resume-пути (wake_thread, wake_blocked,
    work-item resume) отказываются резюмить при lr=0 — нулевой lr всегда corruption,
    и прыжок на null маскирует причину под следствие.

### 4.3.1 Input event synthesis (firmware input service model)

Инъекция Press/Release сама по себе не воспроизводит наблюдаемое поведение железа.
Прошивочный input service гоняет периодический таймер 150ms на каждую нажатую клавишу:
InputTypeLong публикуется на втором тике (300ms), InputTypeRepeat на последующих, а отпускание
раньше второго тика публикует InputTypeShort ПЕРЕД InputTypeRelease. Многие приложения (включая
menu-логику игр) реагируют исключительно на Short/Repeat/Long и игнорируют голый Press.

Поэтому RuntimeHost владеет InputPressModel: физические края Press/Release от адаптеров
трекаются по виртуальному времени, логические события синтезируются в advance_time и на release.
Кроме того, прошивочный gui кладёт ВСЕ события в input_queue безусловно, до любой маршрутизации —
поэтому ввод, пришедший до attach потребителя (dispatcher/viewport у slow-booting приложений),
не дропается: narval буферизует до 8 событий и replay'ит их на pump, пока маршрут не появится.
GUI-виджеты обязаны следовать прошивочной фильтрации типов (активация/навигация на Short/Repeat,
не на Press), иначе один тап срабатывает дважды. В CLI typeless-токен скрипта означает realistic
tap (press + release через два слайса); удержание моделируется явным `:press` без авто-release.

### 4.3.2 Text rendering identity (u8g2 engine)

Текст — это ABI. Приложения раскладывают UI через canvas_string_width и baseline-координаты,
поэтому шрифтовой движок обязан быть попиксельно идентичным прошивочному u8g2, а не «похожим»:

- Битмапы шрифтов — байт-в-байт из u8g2_fonts.c прошивки (helvB08=Primary, haxrcorp4089=Secondary,
  profont11=Keyboard, profont22=BigNumbers), извлекаются tools/extract_u8g2_fonts.py в
  core/src/services/u8g2_font_data.inc. Руками не править — только регенерация.
- u8g2_font.cpp — точный порт декодера: LSB-first bit reader, offset-encoded signed поля,
  RLE-раны с переносом по ширине глифа, baseline-семантика (target_y -= height + glyph_y),
  utf8_width с финальной поправкой ink-width последнего глифа (u8g2 issues #16/#46).
- Самодельные шрифты/фиксированные advance/«усреднённые» метрики запрещены — они и были
  причиной налезания текста. Верификация — сравнение с официальными скриншотами каталога:
  расхождения допустимы только в области игрового состояния/иконок, не в тексте.
- Ротация ориентации реализуется в pixel sink (set_canvas_pixel), а не в шрифтовом движке —
  это покрывает все примитивы единообразно.
- Host-виджеты (submenu и др.) обязаны повторять layout прошивочных modules/*.c точно:
  высоты строк, baseline offsets, selection boxes — по исходникам, не «на глаз».

### 4.4 Firmware services

1. Services разделены по доменам: core/furi, gui/canvas, storage, notification, hardware.
2. Service implementation может хранить host state и выдавать guest handles, но не должен знать про
   CLI/Android.
3. GUI behavior принадлежит firmware services, а не Android UI. Android только показывает framebuffer
   и передаёт input.
4. Первый GUI slice — direct `ViewPort` + `Canvas`; `ViewDispatcher`, scenes и widgets — отдельный
   более поздний слой.
5. Framebuffer canonical format: 128×64, 1bpp, page/column ordering как у Flipper/u8g2. На границе
   UI можно конвертировать, но внутри services формат не должен «плыть».
6. Notification/audio/vibration API в MVP могут быть no-op только там, где это семантически безопасно,
   и должны учитываться в compatibility report.
7. Status LED — модель состояния в `NotificationService`, а не эффект: Android-канвас каждый кадр
   опрашивает `led_color()` и рисует линзу тёмной, пока гость её не зажжёт. Семантика сверена с
   `notification_app.c`: `led_values` стартуют с нуля, сообщения каналов только стейджат значения,
   delay/конец последовательности применяют все три разом; без `do_not_reset` notification-слой
   сбрасывается в конце последовательности (короткий blink гаснет сам); `notification_internal_message`
   пишет постоянный internal-слой, видимый, когда notification-слой чист; hardware blink
   (on_time/period/color bits) перекрывает оба слоя. Последовательности идут очередью за delay'ями
   предыдущих — так работает поток notification в прошивке. Время — virtual clock (`set_time_ms`
   из `advance_time`). Яркость из настроек (`led_brightness`) не моделируется, считается 1.0.

### 4.4.1 Materialized firmware structures (обязательный паттерн)

Большая часть firmware-internal приложений собрана против внутренних хедеров и читает структуры
напрямую, минуя API. Общее правило: если импорт возвращает указатель на firmware-структуру или
record дереференсится гостем — материализуем структуру в guest memory с точным layout из
прошивочного .h, а не возвращаем handle/0/1. Применено: `struct ViewDispatcher` (+0x14 view_port),
`struct ViewPort`, `struct View`, `struct Canvas`, `struct NotificationApp`, `struct Bt`,
`struct Power`, `FuriHalSerialHandle`, `BleGlueC2Info`, `SubGhzDevice` с vtable из synthetic
thunk'ов. Обратная сторона: все `*_get_view`/dispatch-обработчики обязаны принимать И handle И
struct pointer (resolve через ptr-map).

Firmware-internal приложения также встраивают виджет-структуры (`struct Submenu`, `struct Popup`)
в свой app-struct и передают raw guest pointer в widget API вместо handle из `*_alloc`.
`resolve_submenu_handle`/`resolve_popup_handle` привязывают живой host-объект к guest-адресу при
первом использовании (`embedded_*_map_`). При добавлении виджета — сразу делать resolve-функцию,
не ждать корпусного краша.

Out-параметры firmware-функций обязаны писать ровно размер firmware-структуры: guest-код ставит
scratch-буферы НА область сохранённых регистров (`push {r0-r6,lr}; add r0, sp, #N; blx api`), и
запись длиннее структуры затирает stacked-регистры — краш проявляется далеко от места порчи
(подтверждено: `furi_hal_rtc_get_datetime` писал 14 байт вместо 8-байтного `DateTime` и ломал
saved r4 → "invalid view dispatcher" на невинном вызове). Layout сверять с прошивочным .h, не с
интуицией.

Реестровые таблицы `FLIPPER_*` с `*_COUNT`: приложения итерируют `i <= count - 1` — при count=0
цикл уходит в 4G итераций и читает за границу backing. COUNT=1 с одной зануленной записью
(sentinel) корректно завершает оба варианта итерации.

**Неизвестные записи furi_record_open — материализация, не handle (2025-12-18):** fallback
«small-integer handle для неизвестного имени» — краш-класс: settings-приложения дереференсят
записи через internal layout, и запись байта в адрес 0x8 — вопрос первого же store
(input_settings писал vibro-байт в struct InputSettings через запись "input_settings" — рекорд
форков прошивки, собрано против неё). Теперь неизвестные имена материализуются как zeroed
0x100-struct с filler-указателями в pointer-слотах, кэшированно по имени (firmware identity:
та же запись — тот же указатель). Приложения, собранные под прошивку где запись существует,
получают truthful negative «запись есть, сервис инертен».

**Конфликт gui-записи (2025-12-18, нерешён):** plugin_demo (BlueChip demo) дереференсит
record "gui" как struct — читает поле +0x48 firmware-объекта Gui, и падает на handle-токене.
furious_birds наоборот зависает на splash если gui-запись — heap pointer вместо small handle;
контрольные эксперименты чисто изолировали величину возвращаемого значения (не heap layout,
не содержимое struct, не filler) — механизм внутри приложения не реверснут, но детерминирован.
Разрешено в пользу популярного приложения: builtin token-записи (gui, storage, cli и пр.)
остаются handle'ами — их никто из рабочих приложений не дереференсит; материализация действует
только для неизвестных/форковых имён. Если когда-нибудь понадобится plugin_demo — нужен
реверс, почему furious_birds чувствителен к величине gui-указателя, либо per-app profile.

**GPIO frozen-кластер — категоризация и решение (2025-12-18):** 47 frozen/blank
приложений GPIO-категории разложены по импортам. Большинство (gpio-bitbang 8, +spi 6,
i2c, pwm, комбинированные) честно ждут внешнее железо — это корректное поведение
empty backend, не баги. UART-кластер (10 приложений: uart_echo, wifi_mapping,
gemini_ia, flip_trader, malveke и пр.) — единственный где empty-backend изменил бы
состояние ожидания, но RX-данных не будет никогда (на android нет expansion-uart),
поэтому приложения зависли бы просто в другом месте. Решение: furi_hal_uart НЕ
реализуется ни как мост, ни как стаб-продвинутый-backend — нет truthful модели;
frozen состояние этих приложений верное.

**ble gatt capture layer (2025-12-18):** extra-service профили (hid, custom gatt)
компилируют регистрацию сервисов прямо в fap — единственный host-seam это
ble_gatt_service_add/characteristic_init/update. Capture слой зеркалит firmware gatt.c:
service_add пишет out-param (5-й аргумент — stack-marshalled по aapcs), characteristic_init
malloc-копирует 36-байтовый params struct в guest heap (layout эмпирически сверен по
статическим таблицам в hid_ble.fap: uuid16 le на +0x10, bitfield byte +0x20 =
data_prop_type/is_variable/uuid_type по 2 бита в arm little-endian bit order,
props/security/mask на +0x21..+0x23) и пишет instance {copy ptr, handle, descriptor handle};
update читает fixed ptr с source-override или invoke_sync гостевого data-callback'а.
Bridge interface расширен gatt_* методами с default no-op — serial-only мосты валидны.
Android материализует динамические сервисы в gatt server: flush pending сервиса при
следующем service_add или startAdvertising, cccd auto-add для notify, синтез
Report Reference (0x2908) позиционно от 1 — точно для firmware-shaped hid, эвристика
для exotic (descriptor_params capture не реализован — documented gap). Inbound writes
(protocol mode, control point) v1 ack-and-store, event dispatch в гостя не реализован.
Верифицировано mock-мостом: composite report map 140 байт и keyboard-репорты
(0x2c space press/release от injected ok) доходят до bridge boundary byte-exact.
ble_svc_battery/dev_info_start остаются stubs — host-side сервисы не материализуются,
hogp spec это не требует обязательно.

**bt_profile_start — обязан вызывать guest-код (2025-12-18):** firmware
`furi_hal_bt_start_app` вызывает `template->start(params)` — конструктор профиля это ГОСТЕВОЙ
код (статически слинкованный ble_profile_hid_start в приложении), который аллоцирует настоящий
BleProfileHid с report-буферами и svc-handle'ами. Ранняя реализация narval фабриковала generic
struct — все поля, которые инлайн-аксессоры профиля дереференсят, оставались нулями, и первый
kb_press падал на furi_check. Правильная семантика: прочитать template+0 (start fn ptr),
invoke_sync его с params, вернуть результат. Фабрикация остаётся fallback'ом для шаблонов из
зануленного variable-backing'а (serial-приложения). Layout шаблона: {start+0, stop+4,
get_gap_config+8}; FuriHalBleProfileParams = void*. Прецедент зафиксирован как общее правило:
firmware API, чья реализация вызывает guest-callback синхронно, обязан invoke_sync, а не
имитировать результат — иначе struct-инварианты гостя не выполняются.

### 4.4.2 Точные C-layout'ы с padding (подтверждено dcf77_clock_spoof)

Структуры материализуются под **C-ABI с alignment-паддингом**, не packed-интуицией:
firmware `DateTime` = `{u8 h,m,s,day,month; pad@5; u16 year@6; u8 weekday@8}` — 10 байт,
год выровнен на +6, weekday на +8 (dcf77 индексировал `WEEKDAYS[(weekday-1)%7]` — при
packed-записи year@5/weekday@7 читал ноль → `WEEKDAYS[-1]` → garbage `%s` → fault).
Эксперимент с заполнением heap/stack маркером 0xCD («dirty RAM») дал 43 регрессии и был
откачен: приложения валидно читают и занулённые slack-поля, а 0xCD попадает в length/flags
поля структур сильно чаще, чем помогает. Правило: сначала точный layout из .h (включая
alignment), грязная память — только при прямом доказательстве необходимости.

Смежное правило для dispatch-таблиц: НЕЛЬЗЯ привязывать handler с out-параметром к имени функции
с другой сигнатурой «для заполнения таблицы». `furi_hal_spi_release` был привязан к
`hal_usb_set_config`, которая писала `usb_current_config_` по arg1 — т.е. по произвольному мусору
в r1 гостя. Вызов `spi_release` попал на r1 = указатель в кадр caller'а и затёр saved r4 —
corruption, невидимая watchpoint'ам записи (запись шла через host handler напрямую). Void-функции —
`accept_noop`/`return_zero`/`return_one`, не чужой handler.

Дополнительные подтверждённые контракты (BT/USB batch):
- `bt_profile_start` → `FuriHalBleProfileBase*`: поле +0 = `config` = **указатель на шаблон**
  (аргумент), не `template[0]` — `furi_hal_bt_check_profile_type` инлайнится приложениями и
  сравнивает `profile->config == template`. Поля +4..+0x1c — указатели на writable буферы:
  `BleProfileHid` (kb/mouse/consumer_report, svc) дереференсится инлайнированными
  `ble_profile_hid_*` (в api_symbols помечены `-`, т.е. не экспортируются — приложения
  встраивают доступ к полям).
- `furi_hal_usb_set_config(FuriHalUsbInterface* new_if, void* ctx)`: arg1 — ctx, НЕ
  out-pointer. Firmware вызывает `new_if->init(&udev, new_if, ctx)` **синхронно** до возврата
  (api_lock). Воспроизведено: request_block на внутреннем EventFlagObject + finish-хук work
  item'а. `udev[0]` = usbd_driver* — таблица fn-ptr'ов, которую init-колбэк хвостово вызывает
  (`bx [drv+8]`): все слоты = synthetic no-op thunk. Init-колбэк вызывается только если
  `new_if[0]` — указатель в диапазоне loaded image (0x10000000..0x1fffffff): часть приложений
  передаёт в set_config не-интерфейсные структуры/thunk-адреса, и [0] у них — мусор.
- `usbd_devfs` (и прочие `usbd_*`) — DATA symbol: `struct usbd_driver` vtable, все слоты —
  fn-ptr'ы. Должен резолвиться как variable backing, заполненный noop-thunk'ами; иначе
  приложение пишет thunk-адрес в `dev->driver` и прыгает в байты thunk-стаба (0xde01de =
  `udf #0/udf #1` соседнего thunk'а — диагностическая сигнатура «дереференснули function thunk
  как структуру»).
- `usb_hid`/`usb_cdc`/`usb_serial` — экспортируемые `FuriHalUsbInterface` структуры, не
  буферы байт: +0..+0xc init/deinit/wakeup/suspend (noop thunk), +0x10 dev_descr,
  +0x14 cfg_descr, +0x18..+0x20 str_*_descr — указатели на writable буферы, приложения
  патчат VID/PID прямо в них (ldtoypad).
- `struct ViewPort` подтверждённый layout: `+0x10 draw_cb, +0x14 draw_ctx, +0x18 input_cb,
  +0x1c input_ctx` (приложения читают сохранённые колбэки по этим офсетам и chain'ятся;
  +0x14/+0x1c = dispatcher ptr как context).
- `widget_add_button_element`'s `ButtonCallback(GuiButtonType, InputType, void* context)` —
  context в **r2**, не r0.
- Bool-пробы оборудования (`furi_hal_i2c_is_device_ready`, `furi_hal_spi_bus_trx` и т.п.) —
  `return_one`: приложения furi_crash на «устройство не отвечает», а пустой backend обязан
  отвечать «устройство есть».

### 4.5 Storage

1. `/ext` и `/int` — virtual namespaces, backed by app-private host storage.
2. Любой host filesystem adapter обязан jail'ить пути против `../`, symlink escape и absolute-path
   escape.
3. `.fapassets` распаковываются в virtual app assets area, совместимую с ожиданиями приложений.
4. Storage API должен моделировать файлы/директории и ошибки уровня Flipper, а не напрямую торчать
   host errno наружу.

### 4.5.1 Embedded assets и app-scoped пути (подтверждено corpus validation)

1. `.fapassets` ELF-секция — упакованный архив (magic 0x4F4C5A44, version 1):
   u32-счётчики dirs/files, signature blob, затем length-prefixed записи.
   Лоадер обязан распаковывать в `<vfs>/ext/apps_assets/<appid>/` при load,
   как firmware application_assets.c. Appid — имя fap-файла без расширения
   (firmware: path_extract_filename_no_ext), fallback — lowercased manifest name.
2. Пути в архиве length-prefixed, но обычно NUL-терминированы ВНУТРИ length —
   trailing NUL снимается явно перед использованием. Раньше это «работало»
   только потому что host file API обрезает по NUL — случайная корректность.
3. Пути архива — attacker-controlled: absolute, embedded NUL (кроме trailing),
   dot-dot компоненты отвергаются, не нормализуются. Иначе запись вне jail.
4. `/assets/x` → `/ext/apps_assets/<appid>/x`, `/data/x` → `/ext/apps_data/<appid>/x`
   (с auto-mkdir), реализовано в VirtualFilesystem::resolve — единая точка,
   через которую идут ВСЕ storage-операции, как firmware storage_process_alias.
5. flipper_format_read_string сканирует lines за prefix `key:`, значение после
   colon+один байт (space) — файл celebrity документирует это в комментарии.

### 4.5.2 Toolbox streams и saved_struct

1. Toolbox Stream API (stream_*/file_stream_*/string_stream) НЕ то же самое,
   что furi_stream_buffer_* (RTOS stream buffers). Первое — файловая/строковая
   абстракция из lib/toolbox/stream, второе — IPC-примитив. Обе семьи нужны.
2. Narval-backed streams: in-memory buffer + position, file-backed синкается
   при open (read content) и close/free (flush dirty). Покрывает реальные
   паттерны (конфиги, save-файлы). stream_read_line включает \n в результат,
   пропускает \r — точь-в-точь firmware.
3. saved_struct framing: u8 magic, u8 version, u8 flags, u8 pad, u32 timestamp,
   потом сырые байты структуры. Self-consistent — приложения читают только
   своё.

### 4.5.2.1 Infrared transmit pipeline (hardware bridge reference implementation)

1. Все ir-приложения в конечном счёте сходятся в `furi_hal_infrared_async_tx` —
   даже статически слинкованная lib/infrared кормит hal по одной паре
   (duration, level) за вызов data-callback. Поэтому HLE-мост реализован на
   hal-уровне, а не на уровне высоких протоколов: покрытие полное по построению.
2. Pump синхронный: `async_tx_start` гоняет guest callback через invoke_sync
   до LastDone (cap 10000 edges), собирает stream и эмитит IrTransmission
   (carrier + durations + start level). Отклонение от firmware: нет реального
   interrupt-тайминга, но контент stream'а идентичен — encoder state
   детерминирован на протяжении передачи. wait_termination всегда уже done.
3. `infrared_send_raw/_ext` читают guest-массив таймингов напрямую — firmware
   делает то же самое через тот же hal, короче и точнее.
4. Android-мост — эталонная реализация hardware bridge: ConsumerIrManager
   .transmit(freq, pattern) имеет ту же форму что flipper edge stream, поэтому
   это marshalling, не эмуляция. Space-first stream получает leading mark в
   один carrier cycle (физически невидим, сохраняет фазу чередования).
   Телефоны без blaster — correct empty backend по политике 4.6.
5. RX-путь — корректный пустой backend навсегда: ни один android hardware
   не expose'ит ir-приём. Callbacks принимаются и никогда не fire'ятся.
6. hard-float ABI: duty_cycle в s0, не r-регистре. bit_cast из cpu.s[0].
7. `infrared_send` (protocol-level, NEC/Samsung/...) НЕ реализован: требует
   host-side encoders. Большинство приложений линкуют encoder статически и
   не затронуты; импортирующие — documented gap, не silent no-op.

### 4.5.2.2 NFC — полная документация состояния

**Покрытие импортов (corpus: 84/105 NFC/RFID-приложений используют nfc-api).**

Реализовано: correct object model + первый живой срез — iso14443-3a активация,
управляемая реальными картами, которые видит android reader-mode мост.

**Модель потоков (обязательная для всех hardware bridge'ей):**
инжект с android binder-thread только записывает field state; всё, что трогает
guest memory и work queue, материализуется на runtime thread в `NfcService::pump`
(вызывается из runtime_host каждый срез рядом с gui pump — события текут даже
когда приложение заблокировано в view_dispatcher_run).

**Scanner report ABI (подтверждено cepas_reader 2025-12-18):**
NfcScannerEvent — 12 байт по значению в r0-r2 + context в r3: type в r0,
protocol_num в r1, указатель на массив в r2. Массив протоколов — **однобайтовые**
entries (прошивка с -fshort-enums; приложения итерируют ldrb и считают конец
как base + num). Word-sized записи прячут специфичный протокол за нулевыми
старшими байтами базового — приложение никогда не доходит до poller'а, и это
не падает громко: цикл сканирования выглядит «здоровым». Tree-аксессоры
`nfc_protocol_get_parent/has_parent` — статическая таблица из nfc_protocol.c,
обязательна: приложения ходят по ней выбирая самый специфичный протокол.
`bit_buffer_get_data` возвращает lifetime-stable указатель на backing в guest
memory, выделенный при bit_buffer_alloc — приложения держат его через
транзакции и hex-dump'ят ответы напрямую.

**crypto1/bit-level surface (2025-12-18):** crypto1 шифр портирован host-side
bit-exact (LF_POLY/filter-константы, u64 key в r2:r3, by-value 6-byte key struct),
но **ни одно приложение корпуса не импортирует crypto1_* напрямую** — SDK
линкует шифр статически, и guest-математика исполняется на Unicorn нативно без
host-участия. Несущая нагрузку поверхность сегодня — bit-level BitBuffer:
size_bits + parity array + backing mirror, `set_byte_with_parity/get_parity/
append_bit/copy_left/copy_right`, плюс nfc_util parity helpers, iso14443_crc
(init 0x6363, reference vector `60 00 → f5 7b`), bit_lib endian helpers —
они импортируются NFC-приложениями (nfc_magic 203/213). `bit_buffer_set_byte`
исправлен в indexed write (был mis-alias на append). CLI: `narval load` —
структурная валидация ELF с пустым bootstrap-каталогом (все импорты «missing»
по дизайну), `narval info` — настоящий compatibility probe. mf_classic poller
sync-операции остаются honest-error: auth идёт через живой type-A мост с
настоящей картой, не через эмуляцию.

**Scanner path — живой end-to-end (verified на metroflip/badge_audit):**
- android tag discovery → `notify_card_detected(protocols, uid, atqa, sak)` →
  pump синтезирует firmware scanner detection: `NfcScannerEvent` по значению в
  r0-r2 (type=Detected/num/ptr), context в r3
- массив протоколов живёт в per-scanner heap backing — firmware держит его в
  scanner instance стабильно в течение scan-сессии, приложения вправе читать
  после возврата callback'а
- модель presentation id: каждый running scanner получает событие один раз на
  презентацию карты, включая сканеры, запущенные когда карта уже в поле
  (firmware сканирует непрерывно)
- rf-маппинг android: NfcA→iso14443-3a, NfcB→3b, NfcV→iso15693-3, NfcF→felica

**Poller iso14443-3a активация — живая (verified на biovault):**
- данные активации материализуются в guest memory с ТОЧНЫМ firmware layout
  `Iso14443_3aData`: uid[10]@0, uid_len@10, atqa[2]@11, sak@13 (все байты,
  padding отсутствует — проверено против lib/nfc/protocols/iso14443_3a)
- структура обязана быть реальной памятью: приложения читают поля напрямую
- poller callback получает Ready событие: plain mode — `NfcGenericEvent
  {protocol, instance, event_data}` по значению в r0-r2 + context в r3;
  extended mode (`nfc_poller_start_ex`) — `NfcGenericEventEx{poller,
  parent_event_data}` в r0-r1 + context в r2. ABI различаются, оба реализованы
- возврат NfcCommand захватывается через CallbackResult и honour'ится:
  Stop завершает сессию, Reset ре-армит активацию, Continue ре-эмитит после
  guard-интервала 100ms virtual time
- inner protocol-instance handle отдельно от outer poller handle — как в
  firmware два разных объекта; inner используется в событиях и в
  `iso14443_3a_poller_*` transaction surface
- `nfc_poller_get_data` / `iso14443_3a_poller_get_data` → указатель на struct
- pure accessors по точной семантике: `iso14443_3a_get_uid` (указатель на
  offset 0 + len out-param), `get/set_sak`, `get/set_atqa`, `set_uid`,
  `supports_iso14443_4` (SAK bit 0x20)
- `iso14443_3a_poller_activate` ручная активация: пишет card data в caller
  struct при карте в поле, иначе NotPresent
- `iso14443_3a_alloc` — реальная zeroed guest memory 16 байт, не handle

**iso14443-3a poller txrx — живой через card emulator (2025-12, verified
unit-тестами test_nfc_txrx.cpp):**
архитектурный выбор — НЕ live-мост к android transceive per-frame, а
эмулятор карты внутри nfc-сервиса. Причина: poller state machines гоняют
сотни txrx roundtrips в секунду на runtime thread, а android NfcA.transceive —
блокирующий binder I/O; live-мост означал бы cross-thread blocking на каждый
фрейм. Вместо этого android при detection читает до 48 ultralight-страниц
(plain transceive READ 0x30 по 4 страницы, остановка на первой ошибке —
граница памяти карты это норма) и инжектит образ памяти вместе с uid/atqa/sak.
Эмулятор отвечает на txrx из образа: READ(0x30) → ровно 16 байт payload.
CRC в буфер НЕ входит — проверено по mf_ultralight_poller.c апстрима:
standard-frame уровень валидирует CRC «железом» и сообщает валидность через
error code (None/WrongCrc), а гость требует точно
sizeof(MfUltralightPageReadCommandData)==16 байт и отвергает более длинные
кадры как protocol error. Забавная hardware-правда из того же источника:
write-path ждёт Iso14443_3aErrorWrongCrc как признак ACK — ultralight ACK это
4-битный nibble без CRC, поэтому crc-ошибка там это успех. HALT(0x50) →
корректное молчание карты (Timeout, буфер пустой); прочие команды → честный
Timeout, как реальное железо на непонятную команду. Урок: гипотезу о
frame layout всегда сверять с исходником прошивки, первичная реализация
ошибочно добавляла CRC в rx и была поймана именно этой сверкой. Без карты в поле —
Timeout всегда. Mifare Classic и не-ultralight карты деградируют к uid-only
(READ без auth не отвечает — образ пустой), что правдиво. Запись/OTP/counters
заморожены в snapshot — осознанное ограничение эмулятора; полноценный write
потребует hybrid live-моста для write-примитивов.

**Live transceive bridge (2025-12):** снапшот-эмуляция принципиально не
может отвечать на интерактивные команды — crypto1 auth это handshake с
nonce, APDU динамичны, записи меняют состояние. Поэтому при наличии живой
карты в поле все txrx идут LIVE: android NfcReader держит соединение
открытым после probe, нативный мост синхронно вызывает Kotlin transceive
с runtime thread (блокировка правдива — реальные фреймы на железе стоят те
же миллисекунды). Frame-семантика по входам: standard_frame — tx/rx без
crc как есть; raw txrx — у гостя crc в кадре, стрипаем хвост перед
передачей (радио android добавит своё) и добавляем вычисленный crc к ответу.
Пустой ответ моста = timeout = правда карты; fallback на снапшот после
live-отказа ОТСУТСТВУТ сознательно — ответить на команду, которую живая
карта только что отвергла, было бы фабрикацией. Scanner enrichment теперь
репортит и MfClassic (sak 08/18/09/10/11): crypto1 крутится в guest-коде
приложений как и на прошивке, auth-фреймы уходят в настоящую карту.
iso14443-4a теперь репортится и полностью backed (2025-12-18): sak bit 0x20 —
rf-правда T=CL capable, activation синтезируется host-side с точным firmware
layout (Iso14443_4aData — указатель на встроенный 3a struct @0, ats байты @4-8,
t1_tk null потому что SimpleArray internals гость никогда не дереференсит —
accessor реализован нативно), event struct с Ready сидит в том же poller
block. send_block — payload-in/payload-out мост к android IsoDep: блочный
протокол (pcb/chaining/wtx) невидим для caller'а на обеих сторонах — firmware
кодирует его внутри send_block, android внутри nfc-контроллера — поэтому
семантика совпадает 1:1 и мост мелкий. ATS scalar-поля (tl/t0/ta/tb/tc)
остаются нулями: android не экспонирует raw ATS, а фабрикация timing-
параметров — запрещённая ложь; historical bytes backed честно через
IsoDep.historicalBytes. Транспортный trade-off: android допускает одно
tech-соединение на тег, поэтому T=CL карты получают IsoDep-сессию ВМЕСТО raw
NfcA — ultralight/classic никогда не несут IsoDep, взаимоисключение чистое
на практике; гибриды класса mifare plus — осознанное документированное
ограничение. Тесты: tests/test_nfc_iso4a.cpp (5 кейсов — bridge semantics,
truthful timeout без карты/транспорта, точный layout активации, accessor chain,
scanner enrichment).

**Truthful negatives (НЕ ложь успеха — критично, см. регрессию ниже):**
- `iso14443_4a/4b_poller_send_block` → Timeout(3): в error-enums 0=None=success,
  возврат 0 без реального transceive — фабрикация успеха, приложения парсят
  пустой rx-buffer как ответ карты и падают глубоко внутри
- `mf_classic_poller_sync_write_block` → Timeout по той же причине
  (MfClassicError той же формы)
- `iso14443_3a_poller_check_presence` → None при карте, NotPresent иначе
- `nfc_poller_detect` — protocol-aware: карта present И scanner-visible rf
  layer покрывает протокол поллера

**Урок регрессии (2025-12, задокументирован навсегда):**
возврат «успеха» из операций, которые не выполнили реальной работы, хуже
честной ошибки: приложение уходит по success-ветке в неинициализированные
данные. Краш identity.fap — эталонный пример. Правило: partial bridge обязан
ошибаться правдиво на незакрытых операциях.

**Осознанные гэпы:**
- scanner under-reporting: показываем только rf-layer (3a/3b/...), без
  mf_ultralight/classic/iso14443-4 даже когда android techList их знает —
  потому что poller'ы высоких протоколов не реализованы и приложения выберут
  самый специфичный (последний в массиве). Расширять отчёт только вместе с
  реализацией соответствующих poller chains
- mf_ultralight data objects — opaque containers, не memory structs. mf_classic ВЫШЕЛ из этого гэпа (2025-12-18): data object — точный firmware struct
  в guest memory (layout mf_classic.h: iso3a ptr@0, type@4 enum 1 байт + padding, block_read_mask[8]@8,
  key_a_mask u64@40, key_b_mask@48, block[256]x16@56, sizeof=4152), pure-data surface реализован
  полностью: geometry helpers (секторная геометрия берёт ТОЛЬКО sector/block в r0 — type-параметра
  не было никогда, проверено дизассемблированием metroflip call-site + исходником рефакторинга
  d92b0a8), bitmask ops (is/set_block_read — третий аргумент set_block_read это УКАЗАТЕЛЬ на
  16-байтный блок, не bool; trailer копирует только access bits 6..9), is_key_found, get_uid
  (делегирует в base data как firmware), get_base_data, get_sector_trailer_by_sector (прямой
  interior pointer), copy (dest сохраняет собственный base-data pointer), set_sector_trailer_read.
  poller sync операции остаются honest-error, аппаратная цепочка — через live transceive bridge
- card emulation — недостижимо на stock android, не планируется
- `nfc_device_get_data` — 0; device-data objects не полноценные контейнеры

**Device-data layer (host-only, без железа):** `.nfc` parse/serialize,
`nfc_device_load/save`, `nfc_device_get/set_uid` (uid backing в guest heap —
firmware отдаёт прямой указатель), `nfc_device_get_protocol_name` с точным
enum order nfc_protocol.h: ISO14443-3A=0,3B=1,4A=2,4B=3,ISO15693-3=4,FeliCa=5,
MfUltralight=6,MfClassic=7,MfPlus=8,MfDesfire=9,SLIX=10,ST25TB=11,NTAG4xx=12,
Type4Tag=13.

**Android-мост:** NfcReader — reader mode с флагами NFC_A/B/F/V +
SKIP_NDEF_CHECK + NO_PLATFORM_SOUNDS; dedup time-window 1500ms по tag id
(re-presentation после окна — новая презентация); uid/atqa/sak из NfcA;
enable/disable привязан к экрану эмулятора и настройке nfcEnabled; Context
unwrapping до Activity обязателен — Compose отдаёт themed ContextWrapper.

**CLI-верификация:** `NARVAL_INJECT_NFC_AT=<slice>` презентует тестовую карту
(iso14443-3a uid 04DEADBEEF atqa 0x0004 sak 0x08); `NARVAL_TRACE_API=1` печатает
api calls и work-item executions — эталонная проверка: `[work] nfc scanner
detected exec` / `[work] nfc poller ready exec` в реальных corpus-приложениях.

**Road map (по приоритету):**
1. iso14443-4a poller chain: activation=3a+RATS, события той же формы,
   IsoDep transceive мост → APDU-приложения (emv, identity, metroflip)
2. ~~mf_ultralight poller~~ — СДЕЛАНО через card emulator (см. выше);
   ultralight-чтение работает, mf_classic/4a остаются
3. scanner report enrichment из android techList синхронно с (1)/(2)
4. mf_classic: только на NXP-контроллерах, Samsung/Broadcom не умеет —
   capability detection обязателен
5. biovault hang investigation: ex-callback не завершается — либо приложение
   ждёт собственную machinery, либо ABI-нюанс ex-mode; не блокирует остальное

### 4.5.2.3 Bluetooth — serial profile с живым android peripheral

**Покрытие (67/1010 приложений импортируют bt/ble символы).**
- radio lifecycle: `furi_hal_bt_init/start_advertising/stop_advertising` —
  advertising transitions truthful (state хранится), extra_beacon accepts;
  с живым мостом старт/стоп advertising доезжают до настоящего радио
- status: `bt_set_status_changed_callback` fire'ит Connected/Advertising
  на реальные transition'ы централа через pump (раньше молчал всегда —
  семантика flipper'а, к которому никто не парится, без моста остаётся той же)
- GATT: service/characteristic add/delete/init/update — accept-true;
  svc handlers никогда не выполняются потому что custom gatt-профили
  не материализуются. Это честно: narval материализует только serial
- profiles: `ble_profile_serial` возвращает настоящий handle
- keys storage path setters — accepts (нет bonding — нечего хранить)

**Serial slice — живой end-to-end через android ble peripheral:**
host-side `BtService` (correct empty backend без моста) + android
`BlePeripheral` (Kotlin GATT server + advertiser) + jni-мост за портом
`BtService::BleSerialBridge` (start/stop advertising, send_indication
блокирующий до ack централа, update_flow_credit, set_rpc_active,
disconnect). Сервис-uuid flipper serial profile
(8fe5b3d5-...-7acc60fe0000) рекламится с connectable=true; rx/tx/flow
control/rpc status characteristics с encrypted permissions и точной
firmware-семантикой credit'ов (BE uint32, decrement-only, refill через
notify_buffer_is_empty).

**Модель потоков — критичная, отличается от всех остальных jni-входов:**
inbound binder-callbacks (onConnectionStateChange/onMtuChanged/
onCharacteristicWriteRequest/onNotificationSent) НЕ берут pump-mutex —
pump thread может сам блокироваться внутри `sendIndication` в ожидании
ровно того onNotificationSent, который доставляет tx-confirm; вложение
мьютексов было бы взаимной блокировкой. Binder-нити только вызывают
native inject-функции, которые пишут field state под собственным
inject-мьютексом BtService; материализация в guest memory — на runtime
thread в pump, как у nfc. Outbound наоборот держит bridge-мьютекс на всю
длительность blocking send (до 2s worst-case timeout) — зеркало
nfc card round-trip паттерна.

**Android-мост детали:** один централ (serial profile single-link —
второй честно disconnect'ится); mtu default 23 до onMtuChanged;
indication сериализованы строго по одной в полете; timeout ~2s → false,
failed indication НЕ fire'ит tx_confirmed (фабрикация data-sent запрещена);
timeout/decline permission/advertising-unsupported → лог + инертность,
как у nfc. Permissions api 31+: BLUETOOTH_ADVERTISE/CONNECT — единственный
runtime permission flow в shell, живёт в EmulatorScreen; при отказе мост
инертен и логирует правду. Lifecycle enable/disable привязан к экрану
эмулятора и настройке bluetoothEnabled; disable будит застрявший
sendIndication с failure.

**Осознанные гэпы:**
- custom gatt-профили приложений (svc api за `ble_svc_*`) не материализуются
  в android gatt server — только firmware serial profile; accept-true без
  материализации это truthful negative уровня прошивки без peer'ов, но
  приложения с собственными профилями фактически не видны радио — gap
- pairing/bonding модель — android управляет сам через encrypted
  permissions; keys storage в narval остаётся пустым
- HID-over-GATT — отдельный большой профиль, не оценивался

### 4.5.2.4 Plugin loading (.fal) — живая загрузка плагинов

Plugin hosts (flipcraft, dndcharactersheet — 23 приложения импортируют
flipper_application_*, 38 — firmware_api_interface) загружают .fal плагины
по-настоящему. Плагин — тот же relocatable ELF что и .fap (включая .fapmeta
манифест; `stack_size == 0` в манифесте — firmware-признак plugin/library),
поэтому весь pipeline переиспользует FapImageLoader.

**Архитектура:**
- `PluginService` владеет flipper_application_* поверхностью: alloc/free —
  handle-объекты с bytes+manifest+image состоянием; preload читает файл через
  vfs и парсит package; map_to_memory грузит образ в отдельное окно памяти
- окна плагинов: sections 0x11000000+n*16MB, thunks 0x60800000+n*1MB,
  variables 0x70800000+n*1MB — выше главного образа, в том же neighborhood
- cpu thunk-watch region расширен на всё neighborhood 0x60000000+256MB:
  fetch-hook не знает (и не должен) сколько окон реально замаплено, guest код
  там не исполняется вне thunks, цена нулевая
- thunk-диспетчеризация плагина: `ApiDispatcher::adopt_external_placements`
  копирует placement'ы (с loader-назначенными адресами!) в synthetic список
  с ПУСТЫМ handler — пустой std::function в synthetic entry означает
  «резолвить по имени на hit», иначе dispatch застрял бы на handler'ах
  главного образа. Не путать с register_synthetic_thunk, который сам
  выделяет адреса
- variable backing плагинов материализуется теми же populate_variables
  (gui/notification), что и для главного образа — wiring через closure
  `set_variable_populator`, потому что notification backing требует heap,
  которого у plugin-сервиса нет

**Descriptor discovery — точное воспроизведение firmware-механизма:**
entry point плагина — двухкомандный стаб `ldr r0, [pc]; bx lr`, чей embedded
literal при загрузке релокационируется (R_ARM_ABS32 через секцию-символ
.rodata + addend) в runtime-указатель на FlipperAppPluginDescriptor
`{appid, ep_api_version, entry_point}`. Чтение слова по (entry+4) aligned
ПОСЛЕ релокаций воспроизводит вызов стаба без исполнения — все shipped
плагины используют стандартный toolchain-стаб. Гость сам читает поля
дескриптора и вызывает entry_point — исполнение естественно утекает в код
плагина, эмуляция потоков для descriptor-паттерна не нужна.
`flipper_application_alloc_thread` — пока не реализован (отдельный паттерн,
нужен thread model).

**Каталожная правдивость (латентный баг, вскрытый плагинами):**
RuntimeHost historically инициализировал catalog ТОЛЬКО переменными —
импорты функций главного образа проскальзывали lenient-режимом в dispatcher
fallback. Для preload-валидации плагинов это фатально: compatibility mode
обязан отличать implemented от missing. Теперь RuntimeHost использует
build_runtime_catalog() (тот же harvest что static inspect) — planner-решения
правдивы для всех образов. Побочный эффект: missing-функции всплывают
точечно при первом реальном использовании (strtoull для flipcraft), а не
маскируются навсегда.

**Verified:** dndcharactersheet end-to-end — preload→is_plugin→map→
get_descriptor→appid strcmp→view draw/input callbacks плагина исполняются,
UI плагина рендерится («No active character» из .rodata плагина). flipcraft —
вся цепочка map успешна, приложение в своём штатном text-input флоу.

**Manifest materialization:** flipper_application_get_manifest пишет struct
в dedicated high-memory window 0x7f000000+ (firmware отдаёт pointer на
loader-owned struct, гость читает напрямую — handle не подходит).

### 4.5.3 Compatibility measurement discipline

1. Import-level scan (tools/corpus_compat.py) — necessary but not sufficient:
   loadable != runs. Behavioral scan (run + framebuffer ink check) — truth.
   На 2025-12: 134/1010 loadable, из Games sample 20/30 renders, 6 crash,
   4 blank. Crash-сигнатуры: unmapped memory read (stubbed import вернул
   мусор вместо handle), memory fault в guest.
2. Lenient-режим стабит missing imports no-op'ами — возврат 0 там, где ждут
   handle, убивает приложение позже и глубже. Диагностика: сначала
   `narval info <fap> --json` и смотреть missing_symbols.
3. Input widgets (byte_input/number_input/text_input + validators) —
   реализованы по firmware-истине (2025-12-16, ~190 usages в корпусе из 576):
   hex-клавиатура byte_input с byte strip/mini editor слоями, двухрядная
   number_input с sign/enter gating, text input с validator callbacks и
   autohide.
4. Hardware worker backends — реализованы как correct empty backends
   (2025-12-16, ~60 usages): subghz environment/receiver/transmitter/worker
   объектные жизненные циклы + firmware-exact blocks math (reverse_key с
   64-bit AAPCS возвратом, crc8, add_bit); infrared worker поверх hal tx
   pipeline; lfrfid — глубокий кластер: protocol_dict реализован генерически
   (host читает константные поля ProtocolBase прямо из guest memory, поэтому
   работает любая firmware-образная таблица), lfrfid_protocols материализован
   как imported variable — 26 guest-структур с константами, извлечёнными
   verbatim из прошивки; key-файлы читаются/пишутся в настоящем FlipperFormat.
   Известные shallow points empty-уровня: render_uid/render_data/
   render_brief_data не форматируют (per-protocol vtable formatting);
   subghz_protocol_registry отвечает count=0; decoder/encoder vtable-слоты
   никогда не вызываются host'ом. Оставшиеся нереализованные кластеры:
   bit_buffer продвинутые операции, ibutton protocols, rpc.
5. Blank-кластер разрешён полностью (2025-12-16): из 5 blank-приложений
   ровно один был host-багом. Уроки по категориям:
   - view_holder_set_view принимает и module views (submenu, widget), у
     которых нет guest draw callback — redraw pump обязан роутить
     host-backed views через синхронный dispatcher-draw путь, иначе
     приложение blank навсегда (tama_connect, tamagometer_companion — fix).
   - Redraw/publish pipeline не должен gate'иться на полностью пустой guest work queue:
     scene-manager приложения re-enqueue'ят tick каждый слайс, очередь не пуста НИКОГДА, и
     redraw starvation гарантирован. Host-widget views рисуются синхронно из host-state без
     guest ordering hazard — bypass'ят deferral; publish разрешён когда сам dispatch не
     enqueue'ил новой guest-работы. Input host-widget views внутри view_holder идёт через те
     же host handlers, что и dispatcher path (render/input симметричны).
   - Hardware-wait blank — не баг: video_game_module_tool делает
     flasher_init/GPIO в on_enter первой сцены и ждёт ответа внешнего
     Video Game Module; view не переключается — на железе без модуля
     картина та же.
   - Compute-heavy boot — scanner artifact: deadzone прогоняет ~10-20M
     инструкций soft-fp double math (genann neural net init) перед первым
     кадром. На железе это ~300ms, в нарвале это сотни слайсов — за
     пределами scan window. Приложение рендерит (ink 2397 на 1200 слайсах).
     Диагностика: NARVAL_PC_SAMPLE локализует spin без полного трейса.
   - Input-drop amplification — firmware-faithful, не баг: gameoflife
     аллоцирует очередь capacity=1 и делает queue_put с timeout=0 из input
     callback — дроп при занятой очереди задуман в прошивке. На железе
     consumer освобождает очередь за микросекунды, поэтому дропов нет;
     в нарвале compute-bound главный цикл (одно поколение GoL — ~1.4M
     инструкций, ~75 слайсов) не успевает drain'ить между событиями tap'а.
     Доставка байт-в-байт корректна (верифицировано NARVAL_TRACE_QUEUE hex
     дампами: key@byte8, type@byte9 в 12-byte сообщении). Поле пустое —
     ink 0 корректен.

### 4.6 Hardware

1. Не моделируем аппаратное отсутствие NFC/Sub-GHz/IR как ошибку инициализации: на реальном Flipper
   эти устройства физически есть.
2. Default backend — `NullHardware`: устройство существует, но вокруг пусто/ничего не подключено.
3. Следующий уровень — `ScriptedHardware`: виртуальные карты, сигналы, GPIO replay.
4. Долгосрочно возможен `FlipperBridge`: проброс hardware operations на реальное устройство. Это не
   MVP, но seam не должен мешать такому backend'у.

### 4.7 MMIO и модель периферии

Приложения с bare-metal доступом (LL_* драйверы, чтение регистров STM32) раньше умирали
memory-fault'ами на unmapped peripheral window. Текущая модель:

- `MmioDevice` — интерфейс устройства (`mmio_read`/`mmio_write` по offset/size); `CpuEngine` получил
  опциональный `map_mmio(base, size, device)`, реализованный в `UnicornCpuEngine` через `uc_mmio_map`.
- `PeripheralService` мапит два окна: регион периферии STM32 и PPB (0xE0000000). Sparse register
  file (`regs_` map); PPB-чтения возвращают правдоподобные CPUID `0x410FC241` (Cortex-M4 r1p1) и
  DBGMCU_IDCODE `0x20049530`.
- `LL_TIM_Init`/`LL_TIM_OC_Init` реализованы уровнем регистров: обработчик читает guest
  `LL_TIM_InitTypeDef` (prescaler@0, autoreload@8, repetition@16) и пишет PSC/ARR/RCR/CNT/SR в
  register file. Таймерные CNT тикают по virtual clock (64000 тиков/мс).
- `furi_hal_interrupt_set_isr` ставит в очередь "hw-interrupt" GuestWorkItem — callback гостя
  вызывается через стандартный механизм.
- `InputHardwareService` работает через реальные GPIO-адреса (GPIOB:10/11/12, GPIOC:6/13, GPIOH:3)
  — состояние кнопок это честное чтение IDR через ту же register file, а не отдельный виртуальный
  банк. Внешние пины: pc0/pc1/pc3/pb2/pb3/pa4/pa6/pa7.
- SPI/I2C — correct empty backend (политика 4.6): handle_init/acquire/release — no-op,
  is_device_ready → false, tx/rx → false, rx-буферы не трогаем. На реальном флиппере без
  подключённой периферии поведение идентично.
- Важно: float-аргументы API приходят в s-регистрах (hard-float AAPCS), а не в r0-r3/stack —
  stack-индексы `arg32(4+)` считают только целочисленные/указательные параметры.

### 4.8 Host-виджеты GUI (module API)

**Дисциплина измерения текста (подтверждено аудитом 2025-12-18)**: любая геометрия,
зависящая от ширины/высоты текста — выравнивание, переносы, обрезка с ellipsis, ширина
кнопок — обязана измеряться реальными метриками активного u8g2-шрифта
(`active_font(canvas).utf8_width()/glyph_width()/ascent()`), а не константами вроде
«6px на символ». Фиксированные 6px были системным классом багов: центрированный текст
уезжал вполовину ширины, wrap резал не там, `elements_string_fit_width` обрезал строки
вдвое раньше железа. Вертикальное выравнивание — baseline-семантика u8g2: AlignTop
добавляет ascent, AlignCenter — половину, AlignBottom — baseline as-is. Popup/dialog_ex
переключают шрифты как прошивка: header=FontPrimary, text=FontSecondary — ряд layout'ов
(NFC hold-card) помещается в отведённую ширину только из-за узкого secondary.
Guest-структуры, нужные при отрисовке (icon bitmaps), декодируются eager в момент
конфигурирования (set_icon/add_element), потому что в draw-pass нет guest memory.

Виджеты gui modules (submenu, menu, widget, variable_item_list, text_input, file_browser,
popup, dialog_ex, text_box, loading, byte_input, number_input, view_stack) — host-rendered:
`*_get_view` возвращает `ViewObject` с `host_widget_handle`/`host_widget_kind`, отрисовка и
input идут host-side в `GuiService` без guest callbacks. Правила:

- kind ids: 1 submenu, 2 widget, 3 variable_item_list, 4 text_input, 5 file_browser(dialog),
  6 popup, 7 text_box, 8 dialog_ex, 9 loading, 10 byte_input, 11 number_input, 12 menu,
  13 file_browser(module), 14 view_stack, 15 button_menu, 16 empty_screen.
- `view_dispatcher_alloc` возвращает **указатель на материализованный struct ViewDispatcher**
  в guest heap, не handle: firmware-internal приложения дереференсят его (esubghz_chat читает
  `view_port` по +0x14, `draw_callback` по +0x10 и `draw_ctx` по +0x18 — layout старой
  прошивки, официальный `_i.h` держит draw_cb по +0x14). struct пишется по layout'у из
  `view_dispatcher_i.h`/`view_port_i.h`; поля callback'ов заполняются synthetic-thunk
  адресами (`view_dispatcher_draw_callback`/`view_dispatcher_input_callback`), поэтому
  приложение, сохранившее старый callback и chain'ящееся к нему, попадает обратно в host
  dispatch (`dispatch_current_view_draw`/`handle_dispatcher_input`). `*_callback_set`
  с struct-ptr аргументом ставит override в dispatcher (`vp_*_callback`) — pump/input
  гонят через guest-hook. Все dispatcher-аргументы проходят через `resolve_dispatcher`
  (ptr→handle map + fallback handle) — оба представления валидны.
- `furi_thread_flags_wait` блокирует (WaitReason::EventFlag на shared flag word);
  `furi_thread_flags_set` из timer callbacks будит — dab_timer 1 Hz ticker.
- Отрисовка происходит в `pump_redraw` — у неё нет guest memory. Guest-структуры (icon bitmaps)
  декодируются один раз при конфигурировании (`menu_add_item` → `decode_icon_frame`) и хранятся
  в host-объекте.
- GUI pass — это **композитор**: firmware `gui_draw_view_port` вызывается для КАЖДОГО enabled
  viewport в порядке слоёв на одном canvas'е после ОДНОГО clear. Narval воспроизводит это
  batch'ем: `enqueue_view_port_draw` только записывает (layer, handle) в
  `attached_view_ports_` и ставит `gui_pass_requested_`; `pump_redraw` делает один push:
  clear один раз → все enabled viewports по порядку слоёв. Модель «один WorkItem = один
  viewport + clear» стирает ранние viewports последним (пустым) — mdc1200 рисовал 0 ink.
- `view_stack` рисует ВСЕ view стека bottom→top на одном canvas (firmware ViewStack draw),
  включая host-widget view'ы без draw_callback (submenu/text_input/popup внутри стека).
  Dispatch host_widget_kind вынесен в `dispatch_view_draw(view, composite)` — единый путь для
  current_view, view_stack views и dispatcher hooks. composite=false = sole-frame (host draw
  self-clear, queued item clear в prepare); composite=true = слой поверх кадра (host draw на
  scratch + `MonoFramebuffer::or_from`, queued item без clear). `dispatch_view_draw` обязан
  НЕ трогать framebuffer при return false — иначе missing-view стирает последний valid кадр
  (регрессия blinker/net_calculator/tonuino_writer: eager clear перед host-widget lookup).
  `host_widget_handle` в *get_view может хранить raw guest struct ptr — lookup объектов идёт
  через resolve_*_handle (embedded-struct map), не сырой handles_->get.
- Back-навигация единая: `emit_back_navigation(dispatcher)` — navigation callback через
  GuestWorkItem с CallbackResult, иначе `should_exit`.
- Input widgets следуют firmware consumed-маршрутизации: хендлер возвращает consumed,
  и только несъеденный short back всплывает в `emit_back_navigation`. Long/repeat back —
  это backspace/clear внутри виджета, а не выход; ранняя модель «back всегда выходит»
  делала backspace-семантику невыразимой.
- `canvas_get_buffer` отдаёт guest-указатель на зеркало framebuffer в guest heap; `canvas_commit`
  синхронизирует guest→host→guest, поэтому raw-пиксельные записи гостя (Arduboy-порты) попадают
  в кадр.
- `Canvas` тоже материализован: `canvas_arg()` лениво создаёт struct Canvas (0x40) с указателем
  на зеркало framebuffer по **+0x34** (u8g2 tile buffer внутри `fb`), и ВСЕ draw-callback'и
  (`view`, `view_port`, dispatcher hook, view_holder, view_stack) получают его как arg0 вместо
  handle. Arduboy-runtime (`rt_view_port_draw_callback`) и doom-порты читают +0x34 и blit'ят
  0x400 байт напрямую, `canvas_commit` НИКОГДА не вызывая — поэтому у draw-WorkItem'ов есть
  пара хуков: `prepare` (после clear) снапшотит host fb в `draw_fb_snapshot_` и пишет его в
  зеркало, а `finish` (новый `GuestWorkItem::finish(GuestMemory&)`, вызывается сессией по
  завершении item) копирует обратно только изменённые гостем байты — API-рисунки и сырой blit
  композитятся в одном кадре. `canvas_from` резолвит и handle, и struct ptr в один CanvasObject;
  `gui_direct_draw_acquire` возвращает тот же struct ptr.

## 5. FAP/ELF facts, которые считаются подтверждёнными

- FAP — 32-bit little-endian relocatable ARM ELF/EABI5 object, обычно `ET_REL`; загрузка идёт по
  section headers, не по program headers.
- `.fapmeta` содержит magic `0x52474448`, manifest version, API major/minor, hardware target,
  stack size, app version, name и optional icon. Текущая supported manifest version в inspected
  source — 1.
- `.fapassets` — custom assets archive; loader извлекает его в app assets area.
- Apps with `stack_size == 0` являются plugins/libraries, а не standalone apps.
- Entry point вызывается примерно как `int32_t entry(void* args)` после init arrays/static
  constructors; fini/destructors вызываются при выходе.
- Импорты разрешаются по GNU-style hash имени: initial `0x1505`, затем `h = h * 33 + c` для каждого
  byte.
- Loader должен поддерживать как минимум `R_ARM_ABS32`, `R_ARM_REL32`, `R_ARM_TARGET1`,
  `R_ARM_CALL`, `R_ARM_THM_PC22`, `R_ARM_THM_JUMP24`, `R_ARM_THM_MOVW_ABS_NC`,
  `R_ARM_THM_MOVT_ABS`; для сложных Thumb branches нужны trampolines.
- В реальных FAP встречаются обычные `.rel.*` и иногда custom `.fast.rel.*`. Первый этап может не
  поддерживать fast relocations, но должен явно распознавать и диагностировать их.
- Официальный loader требует совпадения API major; minor фактически не участвует в gate. Однако
  Narval по умолчанию использует compatibility mode по фактическим imports, а strict official gate —
  отдельным режимом.
- Последняя проверенная official `api_symbols.csv` имела порядка 4k rows и тысячи функций, но игры
  обычно используют маленькое подмножество.
- В анализированном corpus 15 игр было около 262 unique imports. Tetris — порядка 45 imports.
  Развитие API должно быть corpus-driven, а не «реализуем всё подряд».

## 6. Внешний референс fapemu

Существует desktop Python проект `ZDStudios/Flipper-Zero-Emulator`, компонент `fapemu`:

- использует Unicorn для реального Thumb-2 кода;
- парсит ELF/manifest/relocations;
- реализует часть firmware functions на Python;
- паркует app на blocking `furi_message_queue_get`;
- вызывает guest draw/input callbacks;
- заявлено около 180 функций и запуск нескольких простых catalog apps.

Это важный executable specification/test oracle. Перед копированием кода обязательно проверить
license. Даже если license не позволяет reuse, проект полезен для сравнения архитектурных решений и
поведения. Narval не должен слепо копировать его ограничения: inline threads, отсутствие полноценного
ViewDispatcher и слабая scheduler-модель у нас являются архитектурными задачами первого класса.

## 7. Лицензионные ограничения

1. Flipper firmware GPL-лицензирован. Нельзя бездумно копировать реализации `furi`/`gui`, шрифты или
   assets без явного решения о license posture.
2. Чистая реализация по документации/наблюдаемому ABI предпочтительнее для core runtime.
3. u8g2 и другие third-party компоненты подключаются только после проверки license compatibility.
   Unicorn distribution содержит GPLv2 text и lineage QEMU; перед публичным/commercial distribution
   нужен отдельный license decision. Держать adapter строго заменяемым — часть защиты от этого риска.
4. В репозиторий не коммитятся проприетарные или сомнительные дампы/прошивки/иконки.
5. Системные приложения прошивки (nfc, subghz, snake_game и др.) — GPL-бинарники. Они НЕ
   коммитятся в репозиторий и не бандлятся в APK: Android-клиент скачивает официальный
   resources bundle с update.flipperzero.one в runtime и кеширует локально — та же позиция,
   что и у community-каталога.

## 8. Compatibility policy

Compatibility определяется по символам и поведению, не только по `major.minor`.

Уровни:

```text
Compatible           — все imports реализованы и покрыты поведенческими тестами
Loadable             — все imports разрешаются, но семантика не полностью подтверждена
PartiallyCompatible  — часть imports stubbed/missing, запуск возможен экспериментально
Incompatible         — критические imports отсутствуют или ABI/формат не поддержан
```

CLI обязан уметь выводить:

- manifest API/version/target/stack;
- required imports;
- implemented/stubbed/missing;
- unsupported relocations/sections;
- warnings по API profile.

Режимы resolver'а:

- `strict` — максимально близко к официальному loader: major gate + missing imports = load failure;
- `compatibility` — default: numeric version в основном warning, решают imports/profile;
- `lenient` — экспериментальный запуск с явными stubs и подробным отчётом.

## 9. Правила изменения кода

1. Не создавать god objects и общий mutable `Context`, через который все ходят ко всем.
2. Каждый модуль имеет узкий публичный интерфейс. Если интерфейс шире 5–7 операций, сначала подумать,
   не является ли это несколькими зонами ответственности.
3. Не допускать circular dependencies между loader/runtime/services/cpu.
4. Host platform details не проникают ниже application facade/adapters.
5. Guest/host pointer conversion должен быть явным и проверяемым.
6. Error handling — structured errors/status, не магические `-1` без контекста.
7. Новые API реализуются по corpus priority: сначала частые imports реальных FAP.
8. Для каждой реализуемой группы API нужен минимум unit/integration test или corpus regression case.
9. Не использовать host threads для скрытия scheduling проблем без архитектурного обсуждения.
10. Не коммитить secrets, firmware dumps, реальные пользовательские файлы или большие binary corpus.
11. Комментарии нужны только там, где объясняется неочевидный ABI/layout/scheduler invariant.
12. Любое изменение инвариантов из этого файла должно обновлять этот файл.

## 10. Дизайн продукта и бренд

1. Визуальный язык Android-приложения, логотип, README-баннеры, иконки CLI/help output и любые
   публичные материалы должны быть максимально консистентны с официальным brandbook Flipper Zero.
   Перед финальными дизайн-решениями нужно сверяться с актуальными официальными brand assets, а не
   выдумывать палитру/типографику по памяти.
2. Нельзя копировать логотип Flipper, dolphin mascot или другие охраняемые assets как есть. Narval
   должен иметь собственный знак, но использовать близкую дизайн-систему: контрастная пиксельная
   графика, инженерная точность, оранжево-чёрно-белая энергия, минимализм и ощущение инструмента,
   а не игрушки.
3. Мобильное приложение должно быть очень красивым, функциональным и минималистичным. Главный экран
   не превращается в инженерную панель ради панели: сначала запуск приложений, framebuffer и controls;
   diagnostics, logs и import compatibility доступны, но не захламляют основной flow.
4. Пиксельный экран 128×64 масштабируется без сглаживания. Нельзя размывать framebuffer ради
   «красоты». Допустимы аккуратный bezel/scanline-free crisp rendering, тактильно понятные controls и
   качественная компоновка.
5. CLI и desktop tooling должны выглядеть как часть того же продукта: лаконичный output, одинаковая
   терминология, понятные diagnostics, никакого случайного шумного debug-spew по умолчанию.
6. UX не должен требовать от пользователя знания ELF/API. Ошибки переводятся в понятные категории:
   unsupported API, missing symbols, unsupported relocation, hardware-dependent feature, corrupted
   package. Технические детали доступны expandable/verbose mode.
7. Дизайн-система должна быть зафиксирована отдельно перед Android shell: цвета, typography, spacing,
   iconography, states, empty states, crash/error screens. До этого не делаем случайные визуальные
   решения, которые потом придётся переделывать.

## 11. Этапы реализации

### Stage 0 — foundation

- CMake workspace;
- core library skeleton;
- CLI skeleton;
- structured errors/logging;
- unit test harness.

### Stage 1 — inspectable loader

- ELF32 parser по section headers;
- manifest parser;
- section inventory;
- undefined/import symbol extraction;
- GNU hash implementation;
- `narval info <file.fap>`.

### Stage 2 — memory and relocation planner

- guest memory map;
- section layout allocation;
- `.bss` zeroing;
- relocation parser/planner;
- missing/unsupported relocation diagnostics;
- fast relocation detection.

### Stage 3 — CPU spike

- Unicorn adapter за `CpuEngine`;
- execute simple synthetic Thumb-2 blob;
- hook API thunk addresses;
- save/restore context;
- bounded execution slice.

### Stage 4 — minimal runtime

- API thunk table;
- hard-float integer/pointer marshalling subset;
- guest heap allocator;
- entrypoint invocation;
- libc memory/string subset;
- strict/lenient missing import behavior.

### Stage 5 — interactive core

- virtual clock/timers;
- message queues/mutexes;
- input callback invocation;
- main-loop parking/resumption;
- direct ViewPort/Canvas framebuffer.

### Stage 6 — Android shell

- JNI bridge;
- Compose app picker/logs/errors;
- framebuffer renderer;
- on-screen controls;
- app-private virtual storage.

Позже: `.fapassets`, storage/flipper_format, icons/font fidelity, ViewDispatcher/widgets,
notification behavior, hardware backends, profiles и corpus regression matrix.

## 11.9 IDE / clangd

clangd читает реальные compilation database обеих сборок через симлинки (машинно-локальные,
в .gitignore): `compile_commands.json` в корне -> `build/unicorn/compile_commands.json`
(core/cli/tests, desktop toolchain), `android/app/src/main/cpp/compile_commands.json` ->
`.cxx/Debug/<hash>/arm64-v8a/compile_commands.json` (narval_jni.cpp, NDK clang + sysroot —
jni.h живёт в NDK sysroot, не в JDK). Поиск upward-per-file: cpp/ выигрывает у корня, поэтому
jni-файл никогда не получает desktop-флаги. Если zed/clangd снова краснит jni.h — проверь,
что gradle-сборка регенерировала .cxx (хэш-директория может смениться — пересоздай симлинк).

## 12. Verification

После создания skeleton базовые команды:

```sh
cmake -S . -B build/debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug -j
ctest --test-dir build/debug --output-on-failure
```

Если команды меняются, этот раздел обновляется. Перед завершением задачи нужно прогнать доступные
проверки. Для C++ изменений желательно держать код совместимым с ASan/UBSan отдельной debug-сборкой.


## 12.5 Loader facts, подтверждённые валидацией

- Thumb-2 BL/BLX имеют дальность ±16 МБ. API-thunks на 0x60000000 недостижимы из .text
  напрямую: relocation applier владеет veneer pool (page-aligned сразу за loaded image).
  Out-of-range ветвления retarget'ятся на synthesized `ldr.w pc, [pc]` + literal стабы,
  literal хранит target с Thumb bit для interworking. Это поведение настоящих линкеров,
  не хак.
- R_ARM_TLS_LDO32 (type 42) встречается в ~9% корпуса (newlib TLS errno). Применяется
  как ABS32-приближение с zero TLS base — документированная approximation до появления
  thread pointer emulation. Приложения с TLS-dependent корректностью errno могут
  отличаться по поведению от железа.
- Официальный Flipper loader поддерживает только 6 типов relocations и НЕ поддерживает
  MOVW/MOVT/veneers — Narval осознанно шире официального loader'а.

## 12.6 Rendering facts, подтверждённые валидацией

- `canvas_draw_icon` реализован полностью: Icon struct `{u16 width, u16 height, u8 frame_count,
  u8 frame_rate, pad, const uint8_t** frames}` — frames pointer на offset 8. Формат кадра:
  байт is_compressed, reserved, u16 LE compressed_size, далее heatshrink-поток (window 8,
  lookahead 4, MSB-first, backref index+count biased +1). Несжатые кадры: bitmap сразу после
  флага (offset 1). Декодер проверен на unit-test векторах прошивки байт в байт.
- XBM bitmap: row-major, LSB-first внутри байта, row stride = ceil(width/8).
- `canvas_draw_bitmap` ≠ `canvas_draw_xbm`: bitmap принимает compress-format данные
  (тот же flag+heatshrink формат, что icon frame — flag=1 → u16 stream size @+2, поток @+4;
  flag=0 → raw XBM байты @+1) и декодирует перед блитом. `canvas_draw_xbm` — raw XBM без
  заголовка. Алиас одного на другое — semantic bug (space_invaders: null data → crash;
  pet_your_dolphin: сдвиг на 1 байт → мусорный спрайт).
- `icon_get_frame_data(icon, frame)` возвращает `frames[frame]` — raw compress-format
  указатель включая 4-байтный заголовок. `icon_get_frame_count` → u8 @+4.
  `icon_get_data(icon)` = frame 0.
- u8g2 `bitmap_transparency` (через `canvas_set_bitmap_mode(bool alpha)`): установленные
  биты bitmap рисуются текущим цветом; при transparency=0 (дефолт!) сброшенные биты
  рисуются инверсным цветом (erase), при transparency=1 — пропускаются. Игнорирование
  этого поля — renderer gap: приложения с bitmap_mode(0) не могут стирать.
- `elements_multiline_text_aligned` реализован по firmware семантике: split по \n, width-wrap,
  vertical block adjust (bottom/center), Align enum: Left=0 Right=1 Top=2 Bottom=3 Center=4.
- Экспорт framebuffer в CLI — настоящий PBM P4: row-major, байт = 8 горизонтальных пикселей
  MSB-first. Не путать с внутренним page-форматом Flipper при визуальной проверке.
- Внешние GPIO-пины (`gpio_ext_p*`) инициализируются в InputHardwareService: inline-код прошивки
  дереференсит GpioPin backing напрямую и пишет в MMIO — backing обязан содержать валидный
  virtual port pointer и pin mask, иначе write-through-null.
- Локальная копия прошивки-референса: ~/.cache/flipperzero-firmware ( shallow clone ).
  НЕ ходить в интернет за исходниками прошивки — смотреть локально.
- Диагностика: NARVAL_TRACE_API=1 трейсит каждый API-вызов с аргументами; memory faults
  сообщают точный адрес/направление/размер доступа.

## 13. Corpus validation (2025-12)

Статический анализ 1010 реальных FAP (`tools/corpus_compat.py`):

- 18 приложений fully loadable (нет missing imports);
- из них минимум 7 проверены runtime-валидацией: tictactoe, mandelbrotset, countdown,
  zombiez, fmatrix, dnd_dice_app, paper_plane исполняются без крашей и рисуют
  осмысленный framebuffer (сетка/фигуры/текст узнаваемы в tictactoe).

Реализованные кластеры сверх baseline Tetris:

- libc string family, extended canvas, notification service;
- furi_string в guest heap с printf formatting;
- storage virtual FS с jail против path escape (тесты security-critical);
- ViewDispatcher/View с callback result capture и tick events;
- submenu как первый host-rendered виджет;
- cooperative furi threads с per-thread stacks и blocking joins;
- scene manager через GuestInvoker — синхронные guest callbacks на API boundary.

Известные ограничения corpus validation: «fully loadable» означает только отсутствие
missing imports, не доказательство корректного поведения. Widget/variable_item_list/
text_input/dialogs — следующие по весу кластеры в missing histogram.

### Состояние корпуса на 2025-12-17 (576 приложений, rotating-input scan, slices=300)

```text
interactive 497   — реагируют на ввод верифицируемо
frozen       52   — преимущественно hardware-faithful ожидание (см. анализ ниже)
running      15   — живы, не блокируются, не классифицируются по реакциям
exited        8   — корректные выходы/scan-артефакты (триажированы вручную)
blank         3   — deadzone/gameoflife = compute-distortion виртуального
                    времени (рендерят при длинных бюджетах), video_game_module
                    = hardware display bus
crash         1   — esubghz_chat: null-chained hook на external-serial пути,
                    hardware-dependent
```

### Состояние корпуса на 2025-12-18 (ночная сессия, тот же scan config)

```text
running 569   — включает esubghz_chat после фикса legacy ViewPort layout (+0x0c/+0x14)
exited    5   — hardware-dependent applets, расследованы по одному:
                moisture_sensor/simu_hz_monitor/f0_claude_remote выходят по
                отсутствию периферии/файлов конфигурации (hardware-faithful),
                twentyq — отсутствие данных вопросов, appsearch — applet-модель
blank     2   — deadzone ПРОВЕРЕН длинным бюджетом: рендерит и уходит в
                furi_delay_tick после ~700M инструкций soft-double математики
                (genann NN + движок); не баг, а compute-density приложения
                поверх эмуляции без аппаратного double FP. gameoflife —
                документированный uninitialized-memory кейс (4.1.12)
crash     0   — корпус чист
```

Ключевые фиксы сессии: invoke_sync stack-slot off-by-one (memory fault класс,
pc=0 при возврате из nested blocking continuation — регрессионный тест в
test_host_sync_invoker.cpp), enum/struct width sweep (4.2.13): subghz decoder
layout, serial handle in_use, notification type byte, utf8 state byte.
Покрытие: InputPressModel 7 тестов, queue satisfaction 5 тестов, firmware api
batch 5 тестов — 114/114 зелёные.

Важный методологический инвариант: scan-дельты валидны только внутри одинаковой
конфигурации сканера (тип ввода, бюджет слайсов, реакционные окна). Переходы
interactive→frozen между сканами разных конфигураций доказаны шумом, а не
регрессиями — перед вердиктом «регрессия» обязательна проверка на pre-fix бинаре.
Замороженный кластер массово переоценён: верифицированные категории — корректное
hardware-ожидание (IR entropy, BLE/USB/UART pairing), scan-методология (one-item
меню, диалоги с left/right вместо ok, статичные циферблаты) и внутренняя логика
приложений поверх байт-корректной доставки ввода.

## 12. Текущий проверенный vertical slice

Состояние на 2026-12-08, валидировано end-to-end:

1. **Desktop**: немодифицированный `tetris.fap` загружается, исполняется через Unicorn,
   блокируется на `furi_message_queue_get` вместо busy-polling (1.5k инструкций на полный
   прогон вместо 120k), scripted Back/Long будит main context через continuation и игра
   завершается с кодом 0. Интеграционный тест `TetrisIntegration.CleanExitOnBackLong`
   закрепляет поведение. 40/40 тестов зелёные.
2. **Android**: APK собирается для arm64-v8a и x86_64, Unicorn кросс-компилируется через
   NDK. Проверено в эмуляторе (android-35 x86_64): VIEW intent на `.fap` запускает игру,
   framebuffer стримится в Compose UI на 60fps, шесть кнопок Flipper инжектят input.
   Скриншоты подтверждают live gameplay — фигуры падают и перемещаются между кадрами.
3. **Blocking continuations**: queue get/put, mutex acquire и furi_delay_* — настоящие
   suspension points. `FuriService::try_satisfy_wait` завершает операцию при wake,
   восстанавливая аргументы вызова из захваченного CPU context (r0-r3).
4. **Composition root**: `RuntimeHost` (core/application) — единственная точка сборки
   engine/memory/services/session. CLI и Android JNI используют его, а не ручную wiring.

Актуальные ограничения на 2025-12-17 (исторический список долгов ниже снят:

- furi threads создают execution contexts и работают — см. прецедент alloc_ex в 4.2.11;
- storage /ext|/int реализован на vfs с jail; streams/flipper_format/keys_dict/dir_walk живые;
- JNI error propagation и adopt/release lifecycle — реализованы).

Оставшиеся известные расхождения:

1. Canvas font rendering — приблизительный bitmap-font, не exact u8g2 metrics.
2. Виртуальное время привязано к wall-clock на Android и fixed 10ms/слайс в CLI:
   compute-bound приложения (gameoflife, deadzone) испытывают растянутое виртуальное
   время — документированное отклонение, не баг входных конвейеров.
3. dir_walk filter callback сохраняется, но не вызывается: синхронный guest вызов
   изнутри host API вне текущей модели runtime.
4. Hardware-backed сервисы (NFC radio, subghz, gpio bitbang) — correct empty backends:
   приложения, ожидающие железные события, корректно ждут их вечно, и это верность,
   а не заморозка.

Верификация перед коммитом: `ctest --test-dir build/unicorn` — все тесты должны быть
зелёными; Android: `cd android && gradle assembleDebug`.


## 13. Редизайн Android-приложения (решения по визарду, зафиксированы)

1. **Scope**: лаунчер-библиотека — список установленных fap'ов с иконками, запуск в одно касание,
   импорт/удаление — плюс поддержка официального каталога приложений Flipper с установкой из него.
2. **Стиль**: полная Flipper-стилизация — оранжево-чёрная тема, пиксельные шрифты, монохромная
   графика; приложение ощущается как продолжение устройства, не Material.
3. **Экран игры**: рендерится корпус Flipper целиком — буквально отрисованное устройство в телефоне:
   физические кнопки корпуса являются touch-зонами, framebuffer живёт на «экране» устройства.
   Не абстрактные экранные кнопки, а визуальная эмуляция корпуса.
4. **Боли текущей версии (всё сразу)**: нет библиотеки (системный пикер каждый раз), примитивный
   визуал, неудобные экранные кнопки, нет состояния/памяти о прошлой сессии.
5. Известные факты для реализации: корпус Flipper — горизонтальный, экран 128×64 в верхней части,
   d-pad слева, кнопки A/B/back справа и снизу; официальный каталог приложений хостится на
   github.com/flipperdevices/flipper-application-catalog (API каталога задокументирован там же,
   fap'ы скачиваются по target/api-version устройства).
6. Build-факты Android: сборка — системный `gradle` (НЕ gradlew, его нет в репо) из корня `android/`;
   core-исходники подхватываются через `file(GLOB_RECURSE)`, кешируемый при configure — после
   добавления .cpp в core нужно `touch android/app/src/main/cpp/CMakeLists.txt`, иначе линкер
   молча теряет новые сервисы. Каталог приложений: api catalog.flipperzero.one/api/v0/0, билды
   существуют только под sdk target/api конкретной версии (лежат в json current_build.sdk),
   payload — сырой fap ELF, при неверных координатах приходит json error вместо бинаря.
7. Android lifecycle-факты, подтверждённые на устройстве (SM-S9420):
   - **NFC permission обязателен в манифесте**: `enableReaderMode` регистрирует service callback,
     который framework перевооружает в `NfcActivityManager.onActivityResumed` — без permission
     весь процесс падает с SecurityException при КАЖДОМ resume после первого входа в эмулятор.
     Краш в framework-коде, try/catch в нашем коде его не ловит — только манифест.
   - Pause при уходе в фон реализован заморозкой pump-цикла (`nativeSetPaused`): виртуальное
     время не должно догонять реальное, иначе таймеры срабатывают пачкой при возврате.
   - Живой runtime хранится в process-level singleton (`ActiveRuntime`) — composition state
     (`remember`) не переживает recreate, а сиротский native pump-поток некому остановить.
   - `host->finished()` видит только чистый выход гостя. Cpu-фатал убивает pump-поток молча —
     JNI обязан считать мёртвый pump завершением, иначе экран эмулятора замирает навсегда.
   - Выход из приложения: long-press back (1.2с удержание) — безусловный force-exit в библиотеку;
     навигационная цепочка firmware (unconsumed back → navigation callback) получает шанс первой.
     Chord left+back (700мс) — быстрая альтернатива.
   - Catalog offline: `fetchApplications` возвращает null при сетевой ошибке и НЕ затирает кеш —
     пустой список не является валидным ответом каталога. ConnectivityManager проверяет
     NET_CAPABILITY_INTERNET (permission ACCESS_NETWORK_STATE).
   - adb-верификация: airplane_mode broadcast на Samsung НЕ отключает радио реально — только
     `svc data disable` + `svc wifi disable` дают настоящий offline. Тапы в device-пикселях
     (2340x1080 landscape), back-кнопка корпуса ≈ (1985, 574), long-press = `input swipe x y x y 1500`.
   - Диагностика: `dev.narval.diagnostics.NarvalLog` — единая точка логирования shell. Каждая
     строка идёт в logcat (tag `narval`) И в файл `files/logs/narval.log` (ring buffer 512K→384K,
     writer на daemon-потоке — логирование не должно стопорить render loop). Экспорт из настроек
     через ACTION_SEND text/plain. Ключевые теги: app/run/catalog/nfc/ir/settings/device.
     `NarvalLog.init` + `device` вызываются из MainActivity.onCreate.
   - Настройки показывают только железо, реально существующее на телефоне: NFC-ряд гейтится
     `PackageManager.FEATURE_NFC`, IR-ряд — `ConsumerIrManager.hasIrEmitter()`. Sub-ghz/bluetooth
     тогглов в UI нет: первого радио на телефонах не бывает, второй не имеет host-моста — мёртвые
     настройки не показываем. Ключи в SettingsStore оставлены для совместимости.
   - Runtime permissions на текущем feature-set НЕ нужны: NFC/VIBRATE/INTERNET/ACCESS_NETWORK_STATE —
     install-time normal permissions, IR-blaster открыт. Правило безопасности: все hardware-мосты
     (NfcReader/IrBlaster/EffectPlayer) обязаны деградировать без краша — try/catch вокруг каждого
     системного вызова, потому что appops-отзыв и vendor quirks непредсказуемы.
   - Категории каталога кешируются и на диске (`catalog_categories.json` рядом с listing). UI обязан
     ретраить fetchCategories при смене listing'а + bounded retry loop — одноразовый LaunchedEffect
     при оффлайн-старте оставлял hex-id категорий на экране навсегда.
17. Input у Flipper имеет ДВА независимых механизма доставки, и оба обязаны работать:
    (a) gui routing — viewport input callbacks / view dispatcher, (b) pubsub-рассылка
    через record "input_events" — игры с собственным event loop подписываются через
    furi_pubsub_subscribe и получают InputEvent напрямую. В прошивке input service
    публикует в pubsub, а GUI сам является одним из подписчиков. Инъекция клавиши
    обязана публиковать в оба пути независимо от того, кто consumed. Признак дыры:
    приложение не вызывает view_port_input_callback_set, но импортирует
    furi_pubsub_subscribe и поллит furi_message_queue_get.
